# Tests of the window model (src/model.h), with three labels:
#   unit           model_test: the model's behaviour and edges, logic only
#   model          TLC: Window.tla on nine instances, every reversed witness rejected, code traces checked against the
#                  spec over several seeds, and a faulty model's trace rejected. Needs TLA2TOOLS_JAR and java.
#   model_nightly  TLC: Window.tla on the three largest instances (the nightly workflow)

set(warnings ${NEXUS_WARNINGS})

add_executable(model_test model_test.cpp)
target_link_libraries(model_test PRIVATE nexus_model)
target_compile_options(model_test PRIVATE ${warnings})

# The overlay's rules (src/overlay.h): their unit tests, and the walk whose traces OverlayTrace.tla checks.
add_executable(overlay_test overlay_test.cpp)
target_link_libraries(overlay_test PRIVATE nexus_model)
target_compile_options(overlay_test PRIVATE ${warnings})

# The system hotkey's zoom and fade (src/toggle_motion.h): its unit tests, and the walk whose traces
# ToggleMotionTrace.tla checks.
add_executable(toggle_motion_test toggle_motion_test.cpp)
target_link_libraries(toggle_motion_test PRIVATE nexus_model)
target_compile_options(toggle_motion_test PRIVATE ${warnings})

# The client lock's rules (src/client_lock.h): their unit tests, and the walk whose traces ClientLockTrace.tla checks.
add_executable(client_lock_test client_lock_test.cpp)
target_link_libraries(client_lock_test PRIVATE nexus_model)
target_compile_options(client_lock_test PRIVATE ${warnings})

# The prompt's pending attachments (src/attachments.h): their unit tests, and the walk whose traces
# PromptAttachmentsTrace.tla checks.
add_executable(attachments_test attachments_test.cpp)
target_link_libraries(attachments_test PRIVATE nexus_model)
target_compile_options(attachments_test PRIVATE ${warnings})

# When the window tries an installed client module (src/client_reload_attempts.h): its unit tests.
add_executable(reload_attempts_test reload_attempts_test.cpp)
target_link_libraries(reload_attempts_test PRIVATE nexus_model)
target_compile_options(reload_attempts_test PRIVATE ${warnings})

# The prompt's rendered quotes (src/prompt_quotes.h): what shows, and edits, arrows and copies treating a quote as one unit.
add_executable(prompt_quotes_test prompt_quotes_test.cpp)
target_link_libraries(prompt_quotes_test PRIVATE nexus_model)
target_compile_options(prompt_quotes_test PRIVATE ${warnings})

# The Windows notification's bookkeeping (src/notice_tray.h): its unit tests, and the walk whose traces
# NoticeTrayTrace.tla checks.
add_executable(notice_tray_test notice_tray_test.cpp)
target_link_libraries(notice_tray_test PRIVATE nexus_model)
target_compile_options(notice_tray_test PRIVATE ${warnings})

# Every program the tests run, to build without the rest of the project: cmake --build <dir> --target model_checks
add_custom_target(model_checks DEPENDS model_test overlay_test toggle_motion_test client_lock_test attachments_test prompt_quotes_test
    reload_attempts_test notice_tray_test)

# The walks whose traces TLC checks, which run on Linux and macOS only: a native Windows build has no TLC tests
# (tlc_test below) and so no walks (NEXUS_SERVER_PARTS in CMakeLists.txt).
if(NEXUS_SERVER_PARTS)
    # BusGrants uses an injected registry runner in this headless walk, including on the model-only CI build.
    add_executable(bus_delivery_trace bus_delivery_trace.cpp bus_peer_trace.cpp ${PROJECT_SOURCE_DIR}/src/server/bus_grants.cpp
        ${PROJECT_SOURCE_DIR}/src/server/bus_attachment.cpp ${PROJECT_SOURCE_DIR}/src/server/sha256.cpp)
    target_link_libraries(bus_delivery_trace PRIVATE nexus_durable)
    target_compile_options(bus_delivery_trace PRIVATE ${warnings})
    add_dependencies(model_checks bus_delivery_trace)
    # A bus delivery's body staged as it arrives (src/server/bus_frame.h), for BusBodyStagingTrace.tla.
    add_executable(bus_body_walk bus_body_walk.cpp ${PROJECT_SOURCE_DIR}/src/server/bus_frame.cpp
        ${PROJECT_SOURCE_DIR}/src/server/bus_attachment.cpp ${PROJECT_SOURCE_DIR}/src/server/sha256.cpp)
    target_link_libraries(bus_body_walk PRIVATE nexus_durable)
    target_compile_options(bus_body_walk PRIVATE ${warnings})
    add_dependencies(model_checks bus_body_walk)

    add_executable(trace_walk trace_walk.cpp)
    target_link_libraries(trace_walk PRIVATE nexus_model)
    target_compile_options(trace_walk PRIVATE ${warnings})

    # TabLabel's walk (src/remote.h), for TabLabelTrace.tla: with the window's logic (NEXUS_WINDOW_LOGIC).
    if(NEXUS_WINDOW_LOGIC)
        add_executable(label_walk label_walk.cpp)
        target_link_libraries(label_walk PRIVATE nexus_window_logic)
        target_compile_options(label_walk PRIVATE ${warnings})
        add_dependencies(model_checks label_walk)
    endif()

    # The board scroller's walk (src/scroll_glide.h), for GlideTrace.tla.
    add_executable(glide_walk glide_walk.cpp)
    target_link_libraries(glide_walk PRIVATE nexus_scroll)
    target_compile_options(glide_walk PRIVATE ${warnings})

    add_executable(finger_scroll_walk finger_scroll_walk.cpp)
    target_link_libraries(finger_scroll_walk PRIVATE nexus_scroll)
    target_compile_options(finger_scroll_walk PRIVATE ${warnings})
    add_dependencies(model_checks finger_scroll_walk)

    # Android's finger pan (src/touch_pan.h), for TouchPanTrace.tla.
    add_executable(touch_pan_walk touch_pan_walk.cpp)
    target_link_libraries(touch_pan_walk PRIVATE nexus_touch_pan)
    target_compile_options(touch_pan_walk PRIVATE ${warnings})

    add_executable(overlay_walk overlay_walk.cpp)
    target_link_libraries(overlay_walk PRIVATE nexus_model)
    target_compile_options(overlay_walk PRIVATE ${warnings})

    add_executable(toggle_motion_walk toggle_motion_walk.cpp)
    target_link_libraries(toggle_motion_walk PRIVATE nexus_model)
    target_compile_options(toggle_motion_walk PRIVATE ${warnings})
    add_dependencies(model_checks toggle_motion_walk)

    # The client lock's walk (src/client_lock.h), for ClientLockTrace.tla.
    add_executable(lock_walk lock_walk.cpp)
    target_link_libraries(lock_walk PRIVATE nexus_model)
    target_compile_options(lock_walk PRIVATE ${warnings})

    # The client lock's iOS part (src/ios_lock.h) walked over the real lock, for ClientLockTrace.tla too: the glue is
    # plain C++, built here on the host so that its traces are checked where TLC runs.
    add_executable(ios_lock_walk ios_lock_walk.cpp ${PROJECT_SOURCE_DIR}/src/ios_lock.cpp)
    target_link_libraries(ios_lock_walk PRIVATE nexus_model prax::surface)
    target_compile_options(ios_lock_walk PRIVATE ${warnings})

    # The AI strip's walk (src/sync/ai_strip.h), for AIStripTrace.tla.
    add_executable(strip_walk strip_walk.cpp)
    target_link_libraries(strip_walk PRIVATE nexus_sync)
    target_compile_options(strip_walk PRIVATE ${warnings})

    # The account menu's gesture (src/account_menu.h), for AccountMenuTrace.tla.
    # Attention's walk (src/sync/attention.h), for AttentionTrace.tla.
    add_executable(attention_trace attention_trace.cpp)
    target_link_libraries(attention_trace PRIVATE nexus_sync)
    target_compile_options(attention_trace PRIVATE ${warnings})
    add_dependencies(model_checks attention_trace)

    add_executable(enrollment_cancel_trace enrollment_cancel_trace.cpp)
    target_link_libraries(enrollment_cancel_trace PRIVATE nexus_sync)
    target_compile_options(enrollment_cancel_trace PRIVATE ${warnings})
    add_dependencies(model_checks enrollment_cancel_trace)

    add_executable(login_preparation_trace login_preparation_trace.cpp)
    target_include_directories(login_preparation_trace PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_options(login_preparation_trace PRIVATE ${warnings})
    add_dependencies(model_checks login_preparation_trace)

    # A conversation's login switch (src/sync/hub.cpp), for LoginSwitchTrace.tla.
    add_executable(login_switch_walk login_switch_walk.cpp)
    target_link_libraries(login_switch_walk PRIVATE nexus_sync)
    target_compile_options(login_switch_walk PRIVATE ${warnings})
    add_dependencies(model_checks login_switch_walk)

    # The push of friend status (src/sync/friend_notes.cpp), for FriendPushTrace.tla.
    add_executable(friend_push_walk friend_push_walk.cpp)
    target_link_libraries(friend_push_walk PRIVATE nexus_sync)
    target_compile_options(friend_push_walk PRIVATE ${warnings})
    add_dependencies(model_checks friend_push_walk)

    add_executable(account_menu_walk account_menu_walk.cpp)
    target_link_libraries(account_menu_walk PRIVATE nexus_sync)
    target_compile_options(account_menu_walk PRIVATE ${warnings})

    # The session menu's gesture (src/session_menu.h), for SessionMenuTrace.tla.
    add_executable(session_menu_walk session_menu_walk.cpp)
    target_link_libraries(session_menu_walk PRIVATE nexus_sync)
    target_compile_options(session_menu_walk PRIVATE ${warnings})

    add_executable(watch_walk watch_walk.cpp)
    target_link_libraries(watch_walk PRIVATE nexus_terminal_watch)
    target_compile_options(watch_walk PRIVATE ${warnings})

    # Several sessions of one AI in its tab (src/sync/tab_sessions.h, src/sync/mirror.h), for TabSessionsTrace.tla.
    add_executable(tab_sessions_walk tab_sessions_walk.cpp)
    target_link_libraries(tab_sessions_walk PRIVATE nexus_sync)
    target_compile_options(tab_sessions_walk PRIVATE ${warnings})
    add_dependencies(model_checks tab_sessions_walk)

    # The WSL2 foreground helper's life (src/wsl_foreground.h), for WslForegroundTrace.tla.
    add_executable(wsl_foreground_walk wsl_foreground_walk.cpp)
    target_link_libraries(wsl_foreground_walk PRIVATE nexus_foreground)
    target_compile_options(wsl_foreground_walk PRIVATE ${warnings})
    add_dependencies(model_checks wsl_foreground_walk)

    # Where the device's ssh key is kept (src/link/device_key_store.h), for DeviceKeyMigrationTrace.tla.
    add_executable(device_key_walk device_key_walk.cpp)
    target_link_libraries(device_key_walk PRIVATE nexus_device_key)
    target_compile_options(device_key_walk PRIVATE ${warnings})
    add_dependencies(model_checks device_key_walk)

    # The image menu's gesture (src/image_copy.h; issue #1098), for ImageMenuTrace.tla.
    add_executable(image_menu_walk image_menu_walk.cpp)
    target_link_libraries(image_menu_walk PRIVATE nexus_reply_images)
    target_compile_options(image_menu_walk PRIVATE ${warnings})
    add_dependencies(model_checks image_menu_walk)
    # The window's record of reply images (src/reply_images.h), for ReplyImagesTrace.tla.
    add_executable(reply_images_walk reply_images_walk.cpp)
    target_link_libraries(reply_images_walk PRIVATE nexus_reply_images)
    target_compile_options(reply_images_walk PRIVATE ${warnings})

    # The readiness book of the AI health check (src/server/ai_readiness.h), for AIReadinessTrace.tla.
    add_executable(readiness_walk readiness_walk.cpp)
    target_link_libraries(readiness_walk PRIVATE nexus_ai_health)
    target_compile_options(readiness_walk PRIVATE ${warnings})
    # The health check's looks off the server's loop (src/server/ai_health.h Looks), for HealthLookTrace.tla.
    add_executable(health_look_walk health_look_walk.cpp)
    target_link_libraries(health_look_walk PRIVATE nexus_ai_health)
    target_compile_options(health_look_walk PRIVATE ${warnings})

    add_dependencies(model_checks trace_walk glide_walk overlay_walk lock_walk ios_lock_walk strip_walk watch_walk
        account_menu_walk session_menu_walk)
    add_dependencies(model_checks reply_images_walk find_walk readiness_walk health_look_walk touch_pan_walk)

    # The prompt's pending attachments (src/attachments.h), for PromptAttachmentsTrace.tla.
    # When the window tries an installed client module (src/client_reload_attempts.h), for ReloadRetryTrace.tla.
    add_executable(reload_walk reload_walk.cpp)
    target_link_libraries(reload_walk PRIVATE nexus_model)
    target_compile_options(reload_walk PRIVATE ${warnings})
    add_dependencies(model_checks reload_walk)

    add_executable(attachments_walk attachments_walk.cpp)
    target_link_libraries(attachments_walk PRIVATE nexus_model)
    target_compile_options(attachments_walk PRIVATE ${warnings})
    add_dependencies(model_checks attachments_walk)

    # The Windows notification's bookkeeping (src/notice_tray.h), for NoticeTrayTrace.tla.
    add_executable(notice_tray_walk notice_tray_walk.cpp)
    target_link_libraries(notice_tray_walk PRIVATE nexus_model)
    target_compile_options(notice_tray_walk PRIVATE ${warnings})
    add_dependencies(model_checks notice_tray_walk)

    # The prompt's history (src/prompt_history.h, header only), for PromptHistoryTrace.tla.
    add_executable(prompt_history_walk prompt_history_walk.cpp)
    target_include_directories(prompt_history_walk PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(prompt_history_walk PRIVATE nexus_model)
    target_compile_options(prompt_history_walk PRIVATE ${warnings})
    add_dependencies(model_checks prompt_history_walk)

    # The find bar's cursor over a growing transcript (src/transcript_find.h), for FindCursorTrace.tla: its one source
    # file over the model alone, so the model shards (no window logic, no Prax) build it too.
    add_executable(find_walk find_walk.cpp ${PROJECT_SOURCE_DIR}/src/transcript_find.cpp)
    target_include_directories(find_walk PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(find_walk PRIVATE nexus_model)
    target_compile_options(find_walk PRIVATE ${warnings})

    # The UI voice's session (src/ui_audio_session.h), for UiAudioTrace.tla.
    add_executable(ui_audio_walk ui_audio_walk.cpp)
    target_link_libraries(ui_audio_walk PRIVATE nexus_ui_audio_session)
    target_compile_options(ui_audio_walk PRIVATE ${warnings})
    add_dependencies(model_checks ui_audio_walk)

    # /restart's handshake (src/client_restart.h), for ClientRestartTrace.tla: with the window's logic.
    if(NEXUS_WINDOW_LOGIC)
        add_executable(client_restart_walk client_restart_walk.cpp)
        target_link_libraries(client_restart_walk PRIVATE nexus_window_logic)
        target_compile_options(client_restart_walk PRIVATE ${warnings})
        add_dependencies(model_checks client_restart_walk)
    endif()

endif()

add_test(NAME model_unit COMMAND model_test)
set_tests_properties(model_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME overlay_unit COMMAND overlay_test)
set_tests_properties(overlay_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME toggle_motion_unit COMMAND toggle_motion_test)
set_tests_properties(toggle_motion_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME notice_tray_unit COMMAND notice_tray_test)
set_tests_properties(notice_tray_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME client_lock_unit COMMAND client_lock_test)
set_tests_properties(client_lock_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME attachments_unit COMMAND attachments_test)
set_tests_properties(attachments_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME client_signing_unit COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/client_signing.cmake")
set_tests_properties(client_signing_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME reload_attempts_unit COMMAND reload_attempts_test)
set_tests_properties(reload_attempts_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME prompt_quotes_unit COMMAND prompt_quotes_test)
set_tests_properties(prompt_quotes_unit PROPERTIES LABELS unit TIMEOUT 30)

# What an image's bytes are, and the window's record of the images replies name (src/image_check.h, src/reply_images.h).
add_executable(reply_images_test reply_images_test.cpp)
target_link_libraries(reply_images_test PRIVATE nexus_reply_images)
target_compile_options(reply_images_test PRIVATE ${warnings})
add_test(NAME reply_images_unit COMMAND reply_images_test)
set_tests_properties(reply_images_unit PROPERTIES LABELS unit TIMEOUT 30)
add_dependencies(model_checks reply_images_test)
# What a copy of a reply's image writes, and the gestures that copy and quote it (src/image_clip.h, src/image_copy.h;
# issue #1098): the paragraph-image-paragraph fixture's flavours, the menu, the long press at 999 and 1000 ms, the flash.
add_executable(image_clip_test image_clip_test.cpp)
target_link_libraries(image_clip_test PRIVATE nexus_reply_images)
target_compile_options(image_clip_test PRIVATE ${warnings})
add_test(NAME image_clip_unit COMMAND image_clip_test)
set_tests_properties(image_clip_unit PROPERTIES LABELS unit TIMEOUT 30)

# tlc_test(<name> <module> <cfg> <expect> [PROPERTY p] [SEED s STEPS n AIS f] [FAULTY <fault>] [BOARDS b] [CHURN]
#          [BOARDCHURN]
#          [SEED s STEPS n WINDOWS w LINKWALK] [SEED s STEPS n SUPWALK] [SEED s STEPS n ACCWALK]
#          [WORKERS w] [NIGHTLY] [SHARD] [CAP s] [SPLIT P=A+B] [LABEL] [OVERLAY])
# SPLIT P=A+B declares <name>_rest, every property of the cfg but P, and <name>_temporal_1 and _2, A and B in P's place,
# each with every invariant: the spec defines P as A /\ B, so a large instance's temporal property runs in parts beside
# the rest (tlc.cmake says why).
# WORKERS is TLC's worker count, 2 unless given; ctest reserves that many cores for the test (PROCESSORS), so
# `ctest -j <cores>` keeps one TLC worker per core; in CI a run takes no more workers than the runner's share of cores
# (NEXUS_TLC_CORES, tlc-workers.cmake). SHARD marks an instance that has a CI model shard of its own and
# caps it at that shard's budget (80 s; the function says how it is derived).
# NIGHTLY labels the test model_nightly in place of model: the nightly workflow runs it, the per-commit model job does
# not (it runs `ctest -L '^model$'`). Its TLC run is capped at 300 s, not 60: see the instances below. CAP s caps it at
# s instead, nightly or not; a per-commit cap stays well inside the CI job's 2 minutes (.github/workflows/ci.yml, the
# model shards, says how the per-commit caps and worker counts were measured).
# The caps apply to a local run alone: the nightly, the one place these checks run in CI, configures
# NEXUS_TLC_UNCAPPED, which drops every cap and ctest timeout (CMakeLists.txt).
# With SEED, the walk is trace_walk (the window's model, AIS ais); with LINKWALK, it is tests/sync's link_walk
# (the link, WINDOWS windows), and FAULTY names one of its faults (applier, mirror, tail). Called from tests/sync too.
# With SEED and LABEL, the walk is label_walk (a terminal tab's label, AIS remotes).
# With SEED and OVERLAY, the walk is overlay_walk (the overlay's rules, STEPS steps), and FAULTY names one of its faults
# (hide-unkeyed, hotkey-hides, strand, switch-kept). With GLIDEWALK, it is glide_walk (the board's scroller), and FAULTY keyup its one fault.
# With PANWALK, it is touch_pan_walk (Android's finger pan), and FAULTY one of its faults (cancel, caught).
# With STRIPWALK, it is strip_walk (the AI strip, AIS ais), and FAULTY one of its faults (forget, wait).
# With SUPWALK, it is tests/server's supervisor_walk (an AI tab's driver supervisor), and FAULTY one of its faults
# (turn, resume, queue, ...); REPORTS has it send the driver's reports of child agents, busy and limits; SWAPS has
# swaps adopt the driver alive and retire it, stale, at its idle point; COMPACTIONS has it send its harness's compactions.
# With ACCWALK, it is tests/accounts' accounts_walk (the hub's accounts and ais), and FAULTY one of its faults
# (stay, harness). Called from tests/accounts.
# With RECONNECTWALK, it is tests/sync's reconnect_walk (the window's link making its session again), and FAULTY one of
# its faults (cached, no-reset). Called from tests/sync.
# With SECWALK, it is tests/sync's secrets_walk (the secret dialog: the hub's desk, Drivers over a fake harness, and
# the windows' prompts), and FAULTY one of its faults (store-late, echo, driver, driver-echo). Called from tests/sync.
# With DRIVERWALK, it is the Claude driver's walk (drivers/claude/test/walk.ts, run under Node from its dist/), and
# FAULTY one of its faults (settings, refusal, latch, secret, bus); with DRIVERTESTS, the traces are those of the
# driver's unit tests (test/unit/driver.test.ts). With AGENTSWALK, it is the driver's child-agent walk
# (drivers/claude/test/agents-walk.ts), and FAULTY one of its faults (all-tasks, any-run, no-clear, no-busy,
# no-shells). With NODEWALK <script> DATA <module>, it is another walk of the Claude driver's, by its name under its
# dist/test (title-walk.js: the session's name, FAULTY one of ai-wins, partial, keep, repeat). Each needs
# `npm ci && npm run build` in drivers/claude first. Called from tests/driver.
# With SIMPLEWALK <target> DATA <module>, the walk is that target, run as `<target> SEED STEPS <DATA>.tla
# [--faulty-<FAULTY>]` (find_walk).
# With TSWALK, it is the Tailscale shim's lifecycle walk (src/tailscale/lifecycle/walk, run with the local Go: the
# module has no dependency), and FAULTY one of its faults (ready, url, close, table, down). NODEADLOCK checks a spec
# whose environment may come to rest (TLC's -deadlock).
# With SPRINTWALK, it is nexus_sprint's walk (tools/sprint walk_test.go TestTraceWalk, run with the local Go: the module
# has no dependency), and FAULTY autohook its one fault.
# With PYWALK, it is a walk of the rpc driver, run under python3 from its directory, which needs nothing installed: the
# wake's (drivers/rpc/wake_walk.py), or PYSCRIPT's (turn_walk.py or child_agents_walk.py, writing DATA), and
# FAULTY one of its faults. Called from tests/driver.
find_program(NEXUS_PYTHON3 python3)
# The trace data compaction's planted cases (tla_compact.py, run by tlc.cmake on every walk's module above 100 kB).
# Where the trace checks run (NEXUS_SERVER_PARTS, as tlc_test below); a missing python3 fails the test by name.
if(NEXUS_SERVER_PARTS)
    add_test(NAME tla_compact_unit COMMAND ${NEXUS_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/tla_compact.py --selftest)
    set_tests_properties(tla_compact_unit PROPERTIES LABELS unit TIMEOUT 30)
endif()
find_program(NEXUS_NODE node)
find_program(NEXUS_GO_LOCAL go HINTS "$ENV{HOME}/sdk/bin")
function(tlc_test name module cfg expect)
    # TLC and the walks run on Linux and macOS; a native Windows build defines none of them (NEXUS_SERVER_PARTS).
    if(NOT NEXUS_SERVER_PARTS)
        return()
    endif()
    set(options GOALTRACE ENROLLCANCELTRACE LOGINPREPTRACE SERVICETRACE PICKERTRACE PLUGINTRACE BOARDCHURN CHURN REPORTS SWAPS COMPACTIONS NIGHTLY LINKWALK LABEL OVERLAY LOCKWALK IOSLOCKWALK WATCHWALK GLIDEWALK PANWALK MENUWALK SESSIONMENUWALK SUPWALK PASSWALK ACCWALK
        SECWALK SIGNWALK PASTEWALK RECONNECTWALK RELAYWALK DRIVERWALK DRIVERTESTS AGENTSWALK STRIPWALK SHARD TSWALK SPRINTWALK CONFIGWALK NODEADLOCK BUSDELIVERYTRACE BUSPEERTRACE
        IMAGEWALK ATTACHWALK ATTENTIONWALK PYWALK READYWALK)
    set(one_value CREDITMODE PROPERTY SEED STEPS AIS BOARDS WINDOWS FAULTY WORKERS CAP SPLIT SPLITMODE TEMPORALCFG
        SIMPLEWALK DATA PYSCRIPT PLANTED NODEWALK)
    cmake_parse_arguments(T "${options}" "${one_value}" "SEEDS" ${ARGN})
    # SPLIT P=A+B: <name>_rest checks every property of the cfg but P, and <name>_temporal_1, _2 check A and B in its
    # place, each with every invariant (tlc.cmake, SPLIT); the spec defines A /\ B as P, so between them every property
    # of the cfg is checked. TEMPORALCFG optionally appends model configuration to just the temporal parts.
    if(T_SPLIT)
        if(NOT T_SPLIT MATCHES "^([A-Za-z_][A-Za-z0-9_]*)=([A-Za-z_][A-Za-z0-9_+]*)$")
            message(FATAL_ERROR "tlc_test(${name}): SPLIT is ${T_SPLIT}, not <property>=<part>+<part>")
        endif()
        set(split_property ${CMAKE_MATCH_1})
        string(REPLACE "+" ";" split_parts "${CMAKE_MATCH_2}")
        set(args ${ARGN})
        list(FIND args SPLIT at)
        math(EXPR value_at "${at} + 1")
        list(REMOVE_AT args ${at} ${value_at})
        tlc_test(${name}_rest ${module} ${cfg} ${expect} ${args} SPLITMODE rest:${split_property})
        set(i 0)
        foreach(split_part IN LISTS split_parts)
            math(EXPR i "${i} + 1")
            tlc_test(${name}_temporal_${i} ${module} ${cfg} ${expect} ${args}
                SPLITMODE as:${split_property}=${split_part})
        endforeach()
        return()
    endif()
    set(models_dir "${PROJECT_SOURCE_DIR}/models")
    set(tlc_script "${PROJECT_SOURCE_DIR}/tests/model/tlc.cmake")
    # WORKERS unless given: 1 for a reversed witness or a trace check (a few hundred states, its time the JVM's start
    # and the parse: a second worker adds nothing, and ctest then runs two such checks at once on two cores, 40 s
    # where one at a time took 65, a bin of 22 on hetzner2, 2026-12-03), 2 for a spec instance.
    if(NOT T_WORKERS)
        set(T_WORKERS 2)
        set(walk OFF)
        foreach(option IN LISTS options)
            if(option MATCHES "WALK|TRACE|TESTS" AND T_${option})
                set(walk ON)
            endif()
        endforeach()
        if(NOT expect STREQUAL "pass" OR walk OR DEFINED T_SEED OR DEFINED T_FAULTY OR DEFINED T_SIMPLEWALK
           OR DEFINED T_DATA OR DEFINED T_NODEWALK)
            set(T_WORKERS 1)
        endif()
    endif()
    set(label model)
    set(cap 60)
    if(T_NIGHTLY)
        set(label model_nightly)
        set(cap 300)
    endif()
    # SHARD: the instance is the only test of its CI model shard, so the shard's 2 minutes are its budget. 120 s, less
    # the shard's setup before the tests step (checkout, Java and jar check, configure: p90 14 s, worst 29 s over 50
    # runs of each such shard, 2026-11-15) and the steps after it (2-3 s), leaves 88 s; 80 s keeps a margin, so TLC's
    # own cap (which says how far it got) fires before the job is cancelled. A cap is the run's limit, not its time.
    if(T_SHARD)
        set(cap 80)
    endif()
    if(T_CAP)
        set(cap ${T_CAP})
    endif()
    nexus_tlc_limits(${cap} cap ctest_timeout)
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/${name} -DMODELS=${models_dir}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect} -DWORKERS=${T_WORKERS} -DCAP=${cap})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    if(T_TEMPORALCFG AND T_SPLITMODE MATCHES "^as:")
        list(APPEND defs -DTEMPORALCFG=${T_TEMPORALCFG})
    endif()
    if(T_SPLITMODE)
        list(APPEND defs -DSPLIT=${T_SPLITMODE})
    endif()
    set(driver_dist "${PROJECT_SOURCE_DIR}/drivers/claude/dist/test")
    if(T_BUSPEERTRACE)
        list(APPEND defs -DBUSDELIVERYWALK=$<TARGET_FILE:bus_delivery_trace> -DBUSPEERTRACE=ON)
    elseif(T_BUSDELIVERYTRACE)
        list(APPEND defs -DBUSDELIVERYWALK=$<TARGET_FILE:bus_delivery_trace>)
    endif()
    if(T_GOALTRACE)
        list(APPEND defs -DGOALWALK=$<TARGET_FILE:goals_test>)
    endif()
    if(T_ENROLLCANCELTRACE)
        list(APPEND defs -DENROLLCANCELWALK=$<TARGET_FILE:enrollment_cancel_trace>)
    elseif(T_LOGINPREPTRACE)
        list(APPEND defs -DLOGINPREPWALK=$<TARGET_FILE:login_preparation_trace>)
    elseif(T_SERVICETRACE)
        list(APPEND defs -DSERVICEWALK=$<TARGET_FILE:service_process_functional>)
    elseif(T_PICKERTRACE)
        list(APPEND defs -DPICKERWALK=$<TARGET_FILE:account_picker_trace>)
    elseif(T_ATTENTIONWALK)
        list(APPEND defs -DATTENTIONWALK=$<TARGET_FILE:attention_trace> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_IMAGEWALK)
        list(APPEND defs -DIMAGEWALK=$<TARGET_FILE:reply_images_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_READYWALK)
        list(APPEND defs -DREADYWALK=$<TARGET_FILE:readiness_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_SIMPLEWALK AND T_SEEDS)
        # SEEDS: many walks in one TLC run (tlc.cmake), entries <seed> or <seed>:<fault>; PLANTED, the entry the run
        # must name as the trace it found wrong.
        string(REPLACE ";" "," seeds "${T_SEEDS}")
        list(APPEND defs -DSIMPLEWALK=$<TARGET_FILE:${T_SIMPLEWALK}> -DDATA=${T_DATA} -DSEEDS=${seeds}
             -DSTEPS=${T_STEPS})
        if(T_PLANTED)
            list(APPEND defs -DPLANTED=${T_PLANTED})
        endif()
    elseif(T_SIMPLEWALK)
        list(APPEND defs -DSIMPLEWALK=$<TARGET_FILE:${T_SIMPLEWALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_PLUGINTRACE)
        list(APPEND defs -DWALK=$<TARGET_FILE:trace_walk> -DPLUGINTRACE=ON -DDATA=PluginTabTraceData)
    elseif(T_DRIVERWALK)
        list(APPEND defs -DNODE=${NEXUS_NODE} -DDRIVERWALK=${driver_dist}/walk.js -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_DRIVERTESTS)
        list(APPEND defs -DNODE=${NEXUS_NODE} -DDRIVERTESTS=${driver_dist}/unit/driver.test.js)
    elseif(T_PYWALK)
        if(NOT T_PYSCRIPT)
            set(T_PYSCRIPT wake_walk.py)
        endif()
        # PYSCRIPT: a walk of drivers/rpc, by name, or any walk by its path from the repository's root.
        if(T_PYSCRIPT MATCHES "/")
            set(pywalk ${PROJECT_SOURCE_DIR}/${T_PYSCRIPT})
        else()
            set(pywalk ${PROJECT_SOURCE_DIR}/drivers/rpc/${T_PYSCRIPT})
        endif()
        # NODE too, for a walk that asks the Claude driver beside the rpc one (tests/policy/git_routes_walk.py).
        list(APPEND defs -DPYTHON=${NEXUS_PYTHON3} -DPYWALK=${pywalk} -DNODE=${NEXUS_NODE}
             -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
        if(T_DATA)
            list(APPEND defs -DDATA=${T_DATA})
        endif()
    elseif(T_AGENTSWALK)
        list(APPEND defs -DNODE=${NEXUS_NODE} -DAGENTSWALK=${driver_dist}/agents-walk.js -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_NODEWALK)
        list(APPEND defs -DNODE=${NEXUS_NODE} -DNODEWALK=${driver_dist}/${T_NODEWALK} -DDATA=${T_DATA} -DSEED=${T_SEED}
             -DSTEPS=${T_STEPS})
    elseif(T_CONFIGWALK)
        list(APPEND defs -DCONFIGWALK=${PROJECT_SOURCE_DIR}/tools/config -DGO=${NEXUS_GO_LOCAL} -DSEED=${T_SEED}
             -DSTEPS=${T_STEPS})
    elseif(T_TSWALK)
        list(APPEND defs -DTSWALK=${PROJECT_SOURCE_DIR}/src/tailscale/lifecycle -DGO=${NEXUS_GO_LOCAL} -DSEED=${T_SEED}
             -DSTEPS=${T_STEPS})
    elseif(T_SPRINTWALK)
        list(APPEND defs -DSPRINTWALK=${PROJECT_SOURCE_DIR}/tools/sprint -DGO=${NEXUS_GO_LOCAL} -DSEED=${T_SEED}
             -DSTEPS=${T_STEPS})
    elseif(T_SIGNWALK)
        list(APPEND defs -DSIGNWALK=$<TARGET_FILE:signin_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_PASTEWALK)
        list(APPEND defs -DPASTEWALK=$<TARGET_FILE:signin_paste_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_RECONNECTWALK)
        list(APPEND defs -DRECONNECTWALK=$<TARGET_FILE:reconnect_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_RELAYWALK)
        list(APPEND defs -DRELAYWALK=$<TARGET_FILE:relay_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_SECWALK)
        list(APPEND defs -DSECWALK=$<TARGET_FILE:secrets_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_CREDITMODE)
        list(APPEND defs -DCREDITWALK=$<TARGET_FILE:accounts_walk> -DCREDITMODE=${T_CREDITMODE})
    elseif(T_ACCWALK)
        list(APPEND defs -DACCWALK=$<TARGET_FILE:accounts_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_SUPWALK)
        list(APPEND defs -DSUPWALK=$<TARGET_FILE:supervisor_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_STRIPWALK)
        list(APPEND defs -DSTRIPWALK=$<TARGET_FILE:strip_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS}
             -DAIS=${T_AIS})
    elseif(T_PASSWALK)
        list(APPEND defs -DPASSWALK=$<TARGET_FILE:pass_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_MENUWALK)
        list(APPEND defs -DMENUWALK=$<TARGET_FILE:account_menu_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_SESSIONMENUWALK)
        list(APPEND defs -DSESSIONMENUWALK=$<TARGET_FILE:session_menu_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_GLIDEWALK)
        list(APPEND defs -DGLIDEWALK=$<TARGET_FILE:glide_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_PANWALK)
        list(APPEND defs -DPANWALK=$<TARGET_FILE:touch_pan_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_LINKWALK)
        list(APPEND defs -DLINKWALK=$<TARGET_FILE:link_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS} -DWINDOWS=${T_WINDOWS})
    elseif(DEFINED T_SEED AND T_OVERLAY)
        list(APPEND defs -DOVERLAYWALK=$<TARGET_FILE:overlay_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(DEFINED T_SEED AND T_ATTACHWALK)
        list(APPEND defs -DATTACHWALK=$<TARGET_FILE:attachments_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(DEFINED T_SEED AND T_LOCKWALK)
        list(APPEND defs -DLOCKWALK=$<TARGET_FILE:lock_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(DEFINED T_SEED AND T_IOSLOCKWALK)
        list(APPEND defs -DLOCKWALK=$<TARGET_FILE:ios_lock_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(T_WATCHWALK)
        list(APPEND defs -DWATCHWALK=$<TARGET_FILE:watch_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
    elseif(DEFINED T_SEED AND T_LABEL)
        list(APPEND defs -DWALK=$<TARGET_FILE:label_walk> -DDATA=TabLabelTraceData -DSEED=${T_SEED} -DSTEPS=${T_STEPS}
             -DAIS=${T_AIS})
    elseif(DEFINED T_SEED)
        list(APPEND defs -DWALK=$<TARGET_FILE:trace_walk> -DSEED=${T_SEED} -DSTEPS=${T_STEPS} -DAIS=${T_AIS})
    endif()
    if(T_FAULTY)
        list(APPEND defs -DFAULTY=${T_FAULTY})
    endif()
    if(DEFINED T_BOARDS)
        list(APPEND defs -DBOARDS=${T_BOARDS})
    endif()
    if(T_BOARDCHURN)
        list(APPEND defs -DBOARDCHURN=ON)
    endif()
    if(T_NODEADLOCK)
        list(APPEND defs -DNOCHECK_DEADLOCK=ON)
    endif()
    if(T_CHURN)
        list(APPEND defs -DCHURN=ON)
    endif()
    if(T_REPORTS)
        list(APPEND defs -DREPORTS=ON)
    endif()
    if(T_SWAPS)
        list(APPEND defs -DSWAPS=ON)
    endif()
    if(T_COMPACTIONS)
        list(APPEND defs -DCOMPACTIONS=ON)
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${tlc_script})
    nexus_tlc_processors(${T_WORKERS} processors)
    set_tests_properties(${name} PROPERTIES LABELS ${label} ${ctest_timeout} PROCESSORS ${processors})
endfunction()

tlc_test(tlc_bus_delivery_spec BusDelivery BusDelivery.cfg pass)
tlc_test(tlc_bus_delivery_early_reply BusDelivery witnesses/WBusEarlyReply.cfg invariant PROPERTY AckOnlyDurable)
tlc_test(tlc_bus_delivery_cleared_bubble BusDelivery witnesses/WBusDedupFromBubble.cfg invariant PROPERTY AdmittedOnce)
tlc_test(tlc_bus_delivery_global_receipt BusDelivery witnesses/WBusGlobalReceipt.cfg invariant PROPERTY AckOnlyDurable)
tlc_test(tlc_bus_delivery_trace BusDeliveryTrace BusDeliveryTrace.cfg pass BUSDELIVERYTRACE)
# A pass that acknowledges before its flush (PassOrder::Fault::ReleaseBeforeFlush): AckOnlyDurable rejects its trace.
tlc_test(tlc_bus_delivery_trace_faulty_release_rejected BusDeliveryTrace BusDeliveryTrace.cfg invariant
         PROPERTY AckOnlyDurable BUSDELIVERYTRACE FAULTY release-before-flush)
tlc_test(tlc_bus_delivery_peer_spec BusPeerFilter BusPeerFilter.cfg pass)
# A delivery's body staged as it arrives, never refused for its size (models/BusBodyStaging.tla): the spec, its reversed
# witnesses (the whole body held in memory, a cut delivery's part put in place, a body over a cap refused), the code's
# walks (bus_body_walk) checked against it, and its faulty walk (every body held in memory) rejected.
tlc_test(tlc_bus_staging_spec BusBodyStaging BusBodyStaging.cfg pass)
tlc_test(tlc_bus_staging_witness_no_spill WBusStageNoSpill witnesses/WBusStageNoSpill.cfg invariant PROPERTY MemBounded)
tlc_test(tlc_bus_staging_witness_partial WBusStagePartial witnesses/WBusStagePartial.cfg invariant PROPERTY NeverPartial)
tlc_test(tlc_bus_staging_witness_cap WBusStageCap witnesses/WBusStageCap.cfg liveness)
foreach(seed 1 2 3)
    tlc_test(tlc_bus_staging_trace_seed_${seed} BusBodyStagingTrace BusBodyStagingTrace.cfg pass
             SIMPLEWALK bus_body_walk DATA BusBodyStagingTraceData SEED ${seed} STEPS 400)
endforeach()
tlc_test(tlc_bus_staging_trace_faulty_unbounded_rejected BusBodyStagingTrace BusBodyStagingTrace.cfg invariant
         PROPERTY TraceMatches SIMPLEWALK bus_body_walk DATA BusBodyStagingTraceData SEED 1 STEPS 400 FAULTY unbounded)
foreach(witness Cached:DecisionMatchesEvidence Outage:DecisionMatchesEvidence Stall:DecisionMatchesEvidence
                Forget:FilteredNeverStored)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 property)
    string(TOLOWER "${fault}" name)
    tlc_test(tlc_bus_delivery_peer_witness_${name} BusPeerFilter witnesses/WBusPeer${fault}.cfg invariant
             PROPERTY ${property})
endforeach()
tlc_test(tlc_bus_delivery_peer_trace BusPeerFilterTrace BusPeerFilterTrace.cfg pass BUSPEERTRACE)
# The walk taking a sender the registry once named as an AI with no read begun after the offer: the trace takes the
# code's decision, and DecisionMatchesEvidence rejects it.
tlc_test(tlc_bus_delivery_peer_trace_faulty_cache_rejected BusPeerFilterTrace BusPeerFilterTrace.cfg invariant
         PROPERTY DecisionMatchesEvidence BUSPEERTRACE FAULTY cache)

# The spec, every property, no error. The instances with tens of thousands of states get eight workers: TLC's time on
# them falls nearly in proportion (MCWindow3.cfg 28 s on two workers, 8 s on eight, on the studio at full speed).
tlc_test(tlc_spec_board_terminals MCWindow MCWindowBoard.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_spec_no_ais MCWindow MCWindowEmpty.cfg pass)
tlc_test(tlc_spec_no_board  MCWindow MCWindowNoBoard.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_spec_three_behind_board MCWindow MCWindow3Board.cfg pass WORKERS 8 NIGHTLY)
# Nightly: the three largest instances. With the selection history, every order of it a state of its own: one dashboard,
# two AIs, two terminals and entries of one, 320,760 states (37 s on eight workers in a login session; its form
# without entries, MCWindowBoard.cfg, 8,910, runs above); three AIs in all orders, 384,912 (27 s); entries and
# queues of two, 214,326 (12 s).
# The per-commit job checks every property on the instances above, every witness and every trace. On the studio's CI
# runners TLC runs about four times slower than in a login session (MCWindow3.cfg on eight workers, before the history:
# 8 s in a login session, 31 to 38 s at the utility QoS, which reproduces the CI runs' timings), so these do not fit a
# 60 s cap. 300 s still stops a state space that runs away.
tlc_test(tlc_spec_two_tabs   MCWindow MCWindow.cfg      pass WORKERS 8 NIGHTLY)
tlc_test(tlc_spec_three_tabs MCWindow MCWindow3.cfg     pass WORKERS 8 NIGHTLY)
tlc_test(tlc_spec_long       MCWindow MCWindowLong.cfg  pass WORKERS 8 NIGHTLY)

# Reversed witnesses: each broken variant must be rejected by the property named.
tlc_test(tlc_witness_send_clears_all      WSendClearsAll      WSendClearsAll.cfg      action    PROPERTY SendClearsOnlyItsDraft)
tlc_test(tlc_witness_send_to_active       WSendToActive       WSendToActive.cfg       action    PROPERTY SendTouchesNoOtherTab)
tlc_test(tlc_witness_select_out_of_range  WSelectOutOfRange   WSelectOutOfRange.cfg   invariant PROPERTY ActiveValid)
tlc_test(tlc_witness_send_whitespace      WSendWhitespace     WSendWhitespace.cfg     action    PROPERTY SendResult)
tlc_test(tlc_witness_rewrite_entry        WRewriteEntry       WRewriteEntry.cfg       action    PROPERTY TranscriptsOnlyGrow)
tlc_test(tlc_witness_refused_clears_draft WRefusedClearsDraft WRefusedClearsDraft.cfg action    PROPERTY RefusedChangesNothing)
tlc_test(tlc_witness_queue_to_transcript  WQueueToTranscript  WQueueToTranscript.cfg  action    PROPERTY QueueLeavesTranscripts)
tlc_test(tlc_witness_queue_wrong_tab      WQueueWrongTab      WQueueWrongTab.cfg      action    PROPERTY SendTouchesNoOtherTab)
tlc_test(tlc_witness_send_also_queues     WSendAlsoQueues     WSendAlsoQueues.cfg     action    PROPERTY OnlyQueueTouchesQueues)
tlc_test(tlc_witness_queue_prepends       WQueuePrepends      WQueuePrepends.cfg      action    PROPERTY QueuesOnlyGrow)
tlc_test(tlc_witness_take_newest          WTakeNewest         WTakeNewest.cfg         action    PROPERTY TakeExact)
tlc_test(tlc_witness_append_drops_queued  WAppendDropsQueued  WAppendDropsQueued.cfg  action    PROPERTY QueuesOnlyGrow)
tlc_test(tlc_witness_set_draft_active_too WSetDraftActiveToo  WSetDraftActiveToo.cfg  action    PROPERTY SetDraftExact)
tlc_test(tlc_witness_select_clears_draft  WSelectClearsDraft  WSelectClearsDraft.cfg  action    PROPERTY SelectExact)
tlc_test(tlc_witness_append_wrong_tab     WAppendWrongTab     WAppendWrongTab.cfg     action    PROPERTY AppendExact)
tlc_test(tlc_witness_move_drops_tab       WMoveDropsTab       WMoveDropsTab.cfg       invariant PROPERTY NoTabLost)
tlc_test(tlc_witness_move_duplicates_tab  WMoveDuplicatesTab  WMoveDuplicatesTab.cfg  invariant PROPERTY NoTabDuplicated)
tlc_test(tlc_witness_move_leaves_active   WMoveLeavesActive   WMoveLeavesActive.cfg   action    PROPERTY ActiveAIKept)
tlc_test(tlc_witness_move_leaves_draft    WMoveLeavesDraft    WMoveLeavesDraft.cfg    action    PROPERTY MoveKeepsTabs)
tlc_test(tlc_witness_move_out_of_range    WMoveOutOfRange     WMoveOutOfRange.cfg     action    PROPERTY RefusedChangesNothing)
tlc_test(tlc_witness_move_swaps           WMoveSwaps          WMoveSwaps.cfg          action    PROPERTY MovePlaces)
tlc_test(tlc_witness_send_by_position     WSendByPosition     WSendByPosition.cfg     action    PROPERTY SendTouchesNoOtherTab)
tlc_test(tlc_witness_set_draft_outside    WSetDraftOutsideDrafts WSetDraftOutsideDrafts.cfg invariant PROPERTY TypeOK)
tlc_test(tlc_witness_send_appends_twice   WSendAppendsTwice   WSendAppendsTwice.cfg   action    PROPERTY SendAppendsOne)
tlc_test(tlc_witness_queue_appends_twice  WQueueAppendsTwice  WQueueAppendsTwice.cfg  action    PROPERTY QueueAppendsOne)
tlc_test(tlc_witness_select_reorders      WSelectReorders     WSelectReorders.cfg     action    PROPERTY OnlyMoveReorders)
tlc_test(tlc_witness_append_renames       WAppendRenamesAI WAppendRenamesAI.cfg action  PROPERTY AIsFixed)
# Terminal tabs: added, closed, and kept in their zone after the AIs.
tlc_test(tlc_witness_close_removes_ai WCloseRemovesAI WCloseRemovesAI.cfg invariant PROPERTY NoTabLost)
tlc_test(tlc_witness_close_wrong_tab      WCloseWrongTab      WCloseWrongTab.cfg      action    PROPERTY CloseRemovesExactly)
tlc_test(tlc_witness_close_active_past_end WCloseActivePastEnd WCloseActivePastEnd.cfg invariant PROPERTY ActiveValid)
tlc_test(tlc_witness_close_active_wrong   WCloseActiveWrong   WCloseActiveWrong.cfg   action    PROPERTY CloseActiveRule)
tlc_test(tlc_witness_close_drops_draft    WCloseDropsDraft    WCloseDropsDraft.cfg    action    PROPERTY CloseKeepsAIs)
tlc_test(tlc_witness_add_reuses_id        WAddReusesId        WAddReusesId.cfg        action    PROPERTY AddFreshId)
tlc_test(tlc_witness_add_among_terminals  WAddAmongTerminals  WAddAmongTerminals.cfg  action    PROPERTY AddAppends)
tlc_test(tlc_witness_add_before_ai    WAddBeforeAI    WAddBeforeAI.cfg    invariant PROPERTY ZonesOrdered)
tlc_test(tlc_witness_send_to_terminal     WSendToTerminal     WSendToTerminal.cfg     action    PROPERTY TerminalTakesNoText)
tlc_test(tlc_witness_move_terminal_before_ai WMoveTerminalBeforeAI WMoveTerminalBeforeAI.cfg invariant
         PROPERTY ZonesOrdered)
tlc_test(tlc_witness_move_ai_behind_terminal WMoveAIBehindTerminal WMoveAIBehindTerminal.cfg invariant
         PROPERTY ZonesOrdered)
tlc_test(tlc_witness_move_cross_zone_moves WMoveCrossZoneMoves WMoveCrossZoneMoves.cfg action    PROPERTY RefusedChangesNothing)
# Dashboards: first, moved only among themselves, never closed, never take text.
tlc_test(tlc_witness_move_before_board    WMoveBeforeBoard    WMoveBeforeBoard.cfg    invariant PROPERTY ZonesOrdered)
tlc_test(tlc_witness_move_board_out       WMoveBoardOut       WMoveBoardOut.cfg       action    PROPERTY MovePlaces)
tlc_test(tlc_witness_close_board          WCloseBoard         WCloseBoard.cfg         action    PROPERTY BoardNeverCloses)
tlc_test(tlc_witness_send_to_board        WSendToBoard        WSendToBoard.cfg        action    PROPERTY BoardTakesNoText)
# The selection history: closing the active tab goes back to the tab selected before it.
tlc_test(tlc_witness_close_old_rule       WCloseOldRule       WCloseOldRule.cfg       action    PROPERTY CloseActiveRule)
tlc_test(tlc_witness_close_keeps_history  WCloseKeepsHistory  WCloseKeepsHistory.cfg  invariant PROPERTY HistoryOpen)
tlc_test(tlc_witness_close_forgets_all    WCloseForgetsAll    WCloseForgetsAll.cfg    action    PROPERTY CloseForgets)
tlc_test(tlc_witness_select_keeps_place   WSelectKeepsPlace   WSelectKeepsPlace.cfg   action    PROPERTY SelectMovesToEnd)
tlc_test(tlc_witness_select_appends_again WSelectAppendsAgain WSelectAppendsAgain.cfg invariant PROPERTY HistoryOnce)
tlc_test(tlc_witness_select_skips_history WSelectSkipsHistory WSelectSkipsHistory.cfg invariant PROPERTY HistoryEndsActive)

# The AIs from the server's list (sync/client.h applyAIs): Window.tla with add_ai and remove_ai, behind
# one dashboard with one AI (39,465 states, 9 s on four workers in a login session), and from an empty strip,
# no dashboard and no AI (1,930 states); and their reversed witnesses.
tlc_test(tlc_spec_ais       MCWindow MCWindowAIs.cfg      pass WORKERS 8 SHARD)
tlc_test(tlc_spec_ais_empty MCWindow MCWindowAIsEmpty.cfg pass)
tlc_test(tlc_witness_add_ai_twice     WAddAITwice     WAddAITwice.cfg     invariant PROPERTY NamesOnce)
tlc_test(tlc_witness_add_ai_among_terminals WAddAIAmongTerminals WAddAIAmongTerminals.cfg invariant
         PROPERTY ZonesOrdered)
tlc_test(tlc_witness_add_ai_selects   WAddAISelects   WAddAISelects.cfg   action    PROPERTY AddAIExact)
tlc_test(tlc_witness_remove_ai_active_wrong WRemoveAIActiveWrong WRemoveAIActiveWrong.cfg action
         PROPERTY RemoveActiveRule)
tlc_test(tlc_witness_remove_ai_keeps_history WRemoveAIKeepsHistory WRemoveAIKeepsHistory.cfg invariant
         PROPERTY HistoryOpen)
tlc_test(tlc_witness_close_leaves_history_empty WCloseLeavesHistoryEmpty WCloseLeavesHistoryEmpty.cfg invariant
         PROPERTY HistoryEndsActive)

# The dashboards from the server's list (Model::sync_dashboards): Window.tla with add_board and remove_board, from one
# dashboard and one AI, from two dashboards and no AI, and from an empty strip with the AIs coming and going too; and
# their reversed witnesses.
tlc_test(tlc_spec_boards       MCWindow MCWindowBoards.cfg    pass WORKERS 8 NIGHTLY)
tlc_test(tlc_spec_boards_two   MCWindow MCWindowBoardsTwo.cfg pass WORKERS 8)
tlc_test(tlc_spec_all_empty    MCWindow MCWindowAllEmpty.cfg  pass)
tlc_test(tlc_witness_add_board_twice WAddBoardTwice WAddBoardTwice.cfg invariant PROPERTY BoardNamesOnce)
tlc_test(tlc_witness_add_board_among_ais WAddBoardAmongAIs WAddBoardAmongAIs.cfg invariant PROPERTY ZonesOrdered)
tlc_test(tlc_witness_remove_board_keeps_history WRemoveBoardKeepsHistory WRemoveBoardKeepsHistory.cfg action
         PROPERTY RemoveForgets)
tlc_test(tlc_witness_remove_board_active_wrong WRemoveBoardActiveWrong WRemoveBoardActiveWrong.cfg action
         PROPERTY RemoveActiveRule)

# Trace binding: the real model's random walks, each a behaviour of Window.tla. 1000 steps take every walk's queues past
# four prompts (trace_walk prints the longest).
foreach(seed 1 2 3 4 5)
    tlc_test(tlc_trace_seed_${seed} WindowTrace WindowTrace.cfg pass SEED ${seed} STEPS 1000 AIS 3)
endforeach()
tlc_test(tlc_trace_two_tabs WindowTrace WindowTrace.cfg pass SEED 6 STEPS 1000 AIS 2)
tlc_test(tlc_trace_one_tab  WindowTrace WindowTrace.cfg pass SEED 8 STEPS 1000 AIS 1)
tlc_test(tlc_trace_no_tabs  WindowTrace WindowTrace.cfg pass SEED 7 STEPS 100 AIS 0)
# Every walk above starts with one dashboard; this one with none, as the window's model starts, and this one with two
# and an empty and a repeated name the constructor skips.
tlc_test(tlc_trace_no_board WindowTrace WindowTrace.cfg pass SEED 9 STEPS 1000 AIS 3 BOARDS 0)
tlc_test(tlc_trace_boards_list WindowTrace WindowTrace.cfg pass SEED 12 STEPS 1000 AIS 2 BOARDS 3)
# The AIs coming and going as the server's list does: from the start's three, and from an empty strip, with
# no dashboard and no AI.
tlc_test(tlc_trace_ais_churn WindowTrace WindowTrace.cfg pass SEED 10 STEPS 1000 AIS 3 CHURN)
tlc_test(tlc_trace_ais_fresh WindowTrace WindowTrace.cfg pass SEED 11 STEPS 1000 AIS 0 BOARDS 0 CHURN)
# The dashboards coming and going (add_dashboard, remove_dashboard and sync_dashboards): from two dashboards and three
# AIs, and from an empty strip with the AIs coming and going too.
tlc_test(tlc_trace_boards_churn WindowTrace WindowTrace.cfg pass SEED 13 STEPS 1000 AIS 3 BOARDS 2 BOARDCHURN)
tlc_test(tlc_trace_all_fresh WindowTrace WindowTrace.cfg pass SEED 14 STEPS 1000 AIS 0 BOARDS 0 CHURN BOARDCHURN)

# The binding can fail: a faulty model's trace must be rejected, with the fault in send, in queue and in move.
tlc_test(tlc_trace_faulty_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 FAULTY send)
tlc_test(tlc_trace_faulty_queue_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 1000 AIS 3 FAULTY queue)
tlc_test(tlc_trace_faulty_move_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 FAULTY move)
# And with the queue dropping its oldest prompt past four, and send stripping trailing spaces.
tlc_test(tlc_trace_faulty_queue_cap_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 1000 AIS 3 FAULTY queue-cap)
tlc_test(tlc_trace_faulty_send_trim_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 1000 AIS 3 FAULTY send-trim)
# And with a send of the text just sent appending nothing (a hole the walk had before it sent equal text twice).
tlc_test(tlc_trace_faulty_send_dedup_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 1000 AIS 3 FAULTY send-dedup)
# And with close removing an AI's tab.
tlc_test(tlc_trace_faulty_close_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 FAULTY close)
# And with a dashboard moved among the AIs, and closed.
tlc_test(tlc_trace_faulty_board_move_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 FAULTY board-move)
tlc_test(tlc_trace_faulty_board_close_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 FAULTY board-close)
# And with closing the active tab ignoring the selection history.
tlc_test(tlc_trace_faulty_close_fallback_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 FAULTY close-fallback)
# And with remove_ai leaving the removed tab's id in the selection history.
tlc_test(tlc_trace_faulty_remove_ai_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 CHURN FAULTY remove-ai)
# And with add_dashboard putting the tab behind the AIs, and remove_dashboard leaving its id in the selection history.
tlc_test(tlc_trace_faulty_add_board_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 BOARDCHURN FAULTY add-board)
tlc_test(tlc_trace_faulty_remove_board_rejected WindowTrace WindowTrace.cfg invariant PROPERTY TraceMatches
         SEED 1 STEPS 300 AIS 3 BOARDCHURN FAULTY remove-board)

# The AI tabs from the server's state (src/sync/ai_strip.h): AIStrip.tla on two AIs (three nightly), its
# reversed witnesses (one a window writing its kept drafts over the file other windows share), and the code's random
# walks checked against it, with two faulty walks that must be rejected.
tlc_test(tlc_spec_strip MCAIStrip MCAIStrip.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_spec_strip_three MCAIStrip MCAIStrip3.cfg pass WORKERS 8 NIGHTLY)
# And with another window of the server sharing the kept drafts' file (150,016 states, about 22 s on 4 workers).
tlc_test(tlc_spec_strip_shared MCAIStrip MCAIStripShared.cfg pass WORKERS 8 SHARD)
tlc_test(tlc_witness_strip_draft_goes   WStripDraftGoes         WStripDraftGoes.cfg         invariant PROPERTY DraftsKept)
tlc_test(tlc_witness_strip_bad_name     WStripBadName           WStripBadName.cfg           invariant PROPERTY NamesValid)
tlc_test(tlc_witness_strip_never_removes WStripNeverRemoves     WStripNeverRemoves.cfg      invariant PROPERTY StripExact)
tlc_test(tlc_witness_strip_kept_stays   WStripKeptStays         WStripKeptStays.cfg         invariant PROPERTY KeptOnlyAbsent)
tlc_test(tlc_witness_strip_reorders     WStripReorders          WStripReorders.cfg          action PROPERTY SurvivorsKeepOrder)
tlc_test(tlc_witness_strip_saved_order  WStripIgnoresSavedOrder WStripIgnoresSavedOrder.cfg action PROPERTY NewInSavedOrder)
tlc_test(tlc_witness_strip_no_restore   WStripNoRestore         WStripNoRestore.cfg         action PROPERTY RestoreSaved)
tlc_test(tlc_witness_strip_person_loses WStripPersonLoses       WStripPersonLoses.cfg       action PROPERTY PersonWins)
tlc_test(tlc_witness_strip_blind_rewrite WStripBlindRewrite      WStripBlindRewrite.cfg      invariant PROPERTY FileKeepsOthers)
foreach(seed 1 2 3)
    tlc_test(tlc_strip_trace_seed_${seed} AIStripTrace AIStripTrace.cfg pass STRIPWALK SEED ${seed} STEPS 400
             AIS 2)
endforeach()
tlc_test(tlc_strip_trace_three AIStripTrace AIStripTrace.cfg pass STRIPWALK SEED 4 STEPS 400 AIS 3)
tlc_test(tlc_strip_trace_faulty_forget_rejected AIStripTrace AIStripTrace.cfg invariant PROPERTY TraceMatches
         STRIPWALK SEED 1 STEPS 400 AIS 2 FAULTY forget)
tlc_test(tlc_strip_trace_faulty_wait_rejected AIStripTrace AIStripTrace.cfg invariant PROPERTY TraceMatches
         STRIPWALK SEED 1 STEPS 400 AIS 2 FAULTY wait)

# A terminal tab's label across ssh sessions (src/remote.h TabLabel): TabLabel.tla, its reversed witnesses, and the code's
# random walks checked against it, with a faulty walk that must be rejected.
tlc_test(tlc_label_spec TabLabel TabLabel.cfg pass)
tlc_test(tlc_witness_label_no_mask         WLabelNoMask        WLabelNoMask.cfg        action PROPERTY EndRestores)
tlc_test(tlc_witness_label_mask_sticks     WLabelMaskSticks    WLabelMaskSticks.cfg    action PROPERTY MaskEnds)
tlc_test(tlc_witness_label_before_at_start WLabelBeforeAtStart WLabelBeforeAtStart.cfg action PROPERTY BeforeIsOwn)
tlc_test(tlc_witness_label_no_tail         WLabelNoTail        WLabelNoTail.cfg        action PROPERTY TailRestores)
if(NEXUS_WINDOW_LOGIC)
    foreach(seed 1 2 3)
        tlc_test(tlc_label_trace_seed_${seed} TabLabelTrace TabLabelTrace.cfg pass LABEL SEED ${seed} STEPS 1000 AIS 2)
    endforeach()
    tlc_test(tlc_label_trace_three_remotes TabLabelTrace TabLabelTrace.cfg pass LABEL SEED 4 STEPS 1000 AIS 3)
    tlc_test(tlc_label_trace_faulty_before_rejected TabLabelTrace TabLabelTrace.cfg invariant PROPERTY TraceMatches
             LABEL SEED 1 STEPS 1000 AIS 2 FAULTY before)
endif()

# The UI voice's session (src/ui_audio_session.h): UiAudio.tla, every property; and the worker before its stall check,
# which holds an output that died with a tone in hand for ever, rejected (NoLatch).
tlc_test(tlc_ui_audio_spec UiAudio UiAudio.cfg pass)
tlc_test(tlc_ui_audio_witness_no_watchdog UiAudio witnesses/WUiAudioNoWatchdog.cfg liveness)
# Its code traces (ui_audio_walk: the session, the walk playing the worker, the output and the device), each a
# behaviour of UiAudio.tla; and a worker that forgets the cue a lost output never took, and one that lets a burst go
# with its tone playing, rejected (no step of the spec reaches the code's next state: a deadlock).
foreach(seed 1 2 3)
    tlc_test(tlc_ui_audio_trace_seed_${seed} UiAudioTrace UiAudioTrace.cfg pass SIMPLEWALK ui_audio_walk
             DATA UiAudioTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault untaken busy)
    tlc_test(tlc_ui_audio_trace_faulty_${fault}_rejected UiAudioTrace UiAudioTrace.cfg deadlock
             SIMPLEWALK ui_audio_walk DATA UiAudioTraceData SEED 1 STEPS 600 FAULTY ${fault})
endforeach()
# The phone list's velocity ring. Explore small capacities and replay the production capacity.
foreach(cap 3 4)
    tlc_test(tlc_finger_scroll_cap_${cap} FingerScroll FingerScroll${cap}.cfg pass)
    tlc_test(tlc_finger_scroll_slot_${cap}_rejected FingerScroll witnesses/WFingerScrollSlot${cap}.cfg
             invariant PROPERTY Layout)
    tlc_test(tlc_finger_scroll_clamp_${cap}_rejected FingerScroll witnesses/WFingerScrollClamp${cap}.cfg
             invariant PROPERTY Layout)
endforeach()
tlc_test(tlc_finger_scroll_catch_rejected FingerScroll witnesses/WFingerScrollCatch.cfg
         invariant PROPERTY NoCaughtTap)
foreach(seed 1 2 3)
    tlc_test(tlc_finger_scroll_trace_seed_${seed} FingerScrollTrace FingerScrollTrace.cfg pass
             SIMPLEWALK finger_scroll_walk DATA FingerScrollTraceData SEED ${seed} STEPS 240)
endforeach()
foreach(fault slot clamp catch)
    tlc_test(tlc_finger_scroll_trace_${fault}_rejected FingerScrollTrace FingerScrollTrace.cfg
             invariant PROPERTY TraceMatches SIMPLEWALK finger_scroll_walk
             DATA FingerScrollTraceData SEED 1 STEPS 240 FAULTY ${fault})
endforeach()

# The board's scroller (src/scroll_glide.h): Glide.tla on its small instance, every property.
tlc_test(tlc_glide_spec MCGlide MCGlide.cfg pass NIGHTLY)
# Its reversed witnesses.
tlc_test(tlc_glide_witness_jump_back     WGlideJumpBack      WGlideJumpBack.cfg      action    PROPERTY NeverBack)
tlc_test(tlc_glide_witness_clamp_top     WGlideClampTop      WGlideClampTop.cfg      invariant PROPERTY InRange)
tlc_test(tlc_glide_witness_pad_keeps     WGlidePadKeeps      WGlidePadKeeps.cfg      action    PROPERTY PadStops)
tlc_test(tlc_glide_witness_lost_key_up   WGlideLostKeyUp     WGlideLostKeyUp.cfg     liveness)
tlc_test(tlc_glide_witness_spring_inside WGlideSpringInside  WGlideSpringInside.cfg  invariant PROPERTY SpringAtEnd)
tlc_test(tlc_glide_witness_spring_forever WGlideSpringForever WGlideSpringForever.cfg liveness)
tlc_test(tlc_glide_witness_no_spring     WGlideNoSpring      WGlideNoSpring.cfg      action    PROPERTY LetGoSprings)
tlc_test(tlc_glide_witness_stray_band    WGlideStrayBand     WGlideStrayBand.cfg     invariant PROPERTY NoStrayBand)
# Its code traces, each a behaviour of Glide.tla; and a scroller that loses the arrow's release, and one that leaves a
# finger's band standing past an end, each rejected (no step of the spec reaches its next state: a deadlock).
foreach(seed 1 2 3 4 5)
    tlc_test(tlc_glide_trace_seed_${seed} GlideTrace GlideTrace.cfg pass SEED ${seed} STEPS 1000 GLIDEWALK)
endforeach()
tlc_test(tlc_glide_trace_faulty_keyup_rejected GlideTrace GlideTrace.cfg deadlock SEED 1 STEPS 1000 GLIDEWALK
         FAULTY keyup)
tlc_test(tlc_glide_trace_faulty_pan_end_rejected GlideTrace GlideTrace.cfg deadlock SEED 1 STEPS 1000 GLIDEWALK
         FAULTY pan-end)

# Android's finger pan (src/touch_pan.h): TouchPan.tla with two fingers and a mouse, every property; its reversed
# witnesses, a drag that pans without cancelling its press, a caught finger's lift passed on (a tap where a coast was
# stopped), and a coast that need never end; its code traces, each a behaviour of TouchPan.tla; and a pan that forgets
# the cancel and one that passes the caught lift, each rejected (a deadlock).
tlc_test(tlc_touch_pan_spec MCTouchPan MCTouchPan.cfg pass)
tlc_test(tlc_touch_pan_witness_no_cancel     WTouchPanNoCancel     WTouchPanNoCancel.cfg     invariant
         PROPERTY CancelBeforeBegin)
tlc_test(tlc_touch_pan_witness_caught_leaks  WTouchPanCaughtLeaks  WTouchPanCaughtLeaks.cfg  invariant
         PROPERTY CaughtTakesItsFinger)
tlc_test(tlc_touch_pan_witness_coast_forever WTouchPanCoastForever WTouchPanCoastForever.cfg liveness)
foreach(seed 1 2 3)
    tlc_test(tlc_touch_pan_trace_seed_${seed} TouchPanTrace TouchPanTrace.cfg pass SEED ${seed} STEPS 1000 PANWALK)
endforeach()
tlc_test(tlc_touch_pan_trace_faulty_cancel_rejected TouchPanTrace TouchPanTrace.cfg deadlock SEED 1 STEPS 1000 PANWALK
         FAULTY cancel)
tlc_test(tlc_touch_pan_trace_faulty_caught_rejected TouchPanTrace TouchPanTrace.cfg deadlock SEED 1 STEPS 1000 PANWALK
         FAULTY caught)

# The account menu's one gesture (src/account_menu.h): AccountMenu.tla on two rows, every property.
tlc_test(tlc_account_menu_spec AccountMenu AccountMenu.cfg pass)
# Its reversed witnesses: a lift that leaves the menu open, a sideways move that keeps it, a press on any tab that
# opens it, a slide across a row after the press went down that moves the tab.
tlc_test(tlc_account_menu_witness_lift_keeps_open WAccountMenuLiftKeepsOpen WAccountMenuLiftKeepsOpen.cfg invariant
         PROPERTY LiftCloses)
tlc_test(tlc_account_menu_witness_sideways_keeps WAccountMenuSidewaysKeeps WAccountMenuSidewaysKeeps.cfg invariant
         PROPERTY SidewaysIsTheTabsMove)
tlc_test(tlc_account_menu_witness_any_tab_opens WAccountMenuAnyTabOpens WAccountMenuAnyTabOpens.cfg invariant
         PROPERTY OpensOnlyOnTheActiveTab)
tlc_test(tlc_account_menu_witness_decided_moves WAccountMenuDecidedMoves WAccountMenuDecidedMoves.cfg invariant
         PROPERTY DecidedStaysTheMenu)
# Its code traces, each a behaviour of AccountMenu.tla; and a gesture that keeps the menu on a sideways move,
# rejected (no step of the spec reaches its next state: a deadlock).
foreach(seed 1 2 3 4 5)
    tlc_test(tlc_account_menu_trace_seed_${seed} AccountMenuTrace AccountMenuTrace.cfg pass SEED ${seed} STEPS 1000
             MENUWALK)
endforeach()
tlc_test(tlc_account_menu_trace_faulty_sideways_rejected AccountMenuTrace AccountMenuTrace.cfg deadlock SEED 1
         STEPS 1000 MENUWALK FAULTY sideways)

# The session menu's one gesture (src/session_menu.h): SessionMenu.tla on three rows, every property, the shipped settings.
tlc_test(tlc_session_menu_spec SessionMenu SessionMenu.cfg pass)
# The same with the other settings: the rows stop at the ends (ui_flags session_menu_wrap_sessions; shipped on since
# 2026-12-05) and the menu does not follow a Command tab key (session_menu_follows_tab_step; shipped on).
tlc_test(tlc_session_menu_spec_wrap SessionMenu SessionMenuWrap.cfg pass)
# Its reversed witnesses: a click that leaves no menu open (the press-and-hold menu it replaced), a press on any tab
# that opens it, a sideways move that keeps it, a slide across a row after the press went down that moves the tab, an
# Escape that keeps it, arrows that wrap or clamp against the setting, a press off the rows that keeps it; and for Command-Up/Down, a
# step that shows the session at once, a menu opened with its top row lit, an Escape that picks, a key that closes the
# menu and goes on, and a keyed menu that loses its light to the pointer; for the Command tab keys, a menu left open on
# the terminal, following that ends there, a session switched in the tab left behind, a menu opened unasked, keys that
# stop at the row's ends rather than wrap round it; for the
# bindings that pass, every binding passing and a listed one swallowed.
foreach(w "click_closes;ClickCloses;AClickLeavesItOpen" "any_tab_opens;AnyTabOpens;OpensOnlyOnTheActiveTab"
        "sideways_keeps;SidewaysKeeps;SidewaysIsTheTabsMove" "decided_moves;DecidedMoves;DecidedStaysTheMenu"
        "escape_keeps;EscapeKeeps;EscapeCloses" "arrows_clamp;ArrowsClamp;ArrowsClampUnlessWrap"
        "arrows_wrap;ArrowsWrap;ArrowsClampUnlessWrap"
        "outside_keeps;OutsideKeeps;PressOffTheRowsCloses" "command_switches;CommandSwitches;ShownOnlyByPick"
        "command_opens_top;CommandOpensTop;CommandOpensOnTheShown" "escape_picks;EscapePicks;EscapeRestores"
        "other_closes;OtherCloses;OpenIsModal" "keyed_loses;KeyedLoses;KeyedAlwaysLit"
        "follow_stays_on_terminal;FollowStaysOnTerminal;MenuUnderTheSelectedAI"
        "follow_forgets;FollowForgets;FollowLastsWhileHeld" "follow_switches;FollowSwitches;TabKeyIsStandard"
        "follow_unasked;FollowUnasked;NoFollowUnasked" "unlisted_passes;UnlistedPasses;OnlyListedLeave"
        "pass_swallowed;PassSwallowed;PassClosesOnTheAI" "tabs_clamp;TabsClamp;TabKeyIsStandard")
    list(GET w 0 name)
    list(GET w 1 module)
    list(GET w 2 property)
    tlc_test(tlc_session_menu_witness_${name} WSessionMenu${module} WSessionMenu${module}.cfg invariant
             PROPERTY ${property})
endforeach()
# Its code traces, each a behaviour of SessionMenu.tla; and a gesture that keeps the menu on a sideways move, one whose
# click leaves no menu open, a host that shows the session Command-Up/Down lights at once, a gesture whose following
# ends on the terminal, and an open menu that lets every binding through, rejected (no step of the
# spec reaches its next state: a deadlock).
foreach(seed 1 2 3 4 5)
    tlc_test(tlc_session_menu_trace_seed_${seed} SessionMenuTrace SessionMenuTrace.cfg pass SEED ${seed} STEPS 1000
             SESSIONMENUWALK)
endforeach()
foreach(fault sideways click command follow pass)
    tlc_test(tlc_session_menu_trace_faulty_${fault}_rejected SessionMenuTrace SessionMenuTrace.cfg deadlock SEED 1
             STEPS 1000 SESSIONMENUWALK FAULTY ${fault})
endforeach()

# The overlay (Overlay.tla): the whole state space, a witness per property, code traces, and faulty traces rejected.
tlc_test(tlc_window_plugin_groups_trace PluginTabTrace PluginTabTrace.cfg pass PLUGINTRACE)
tlc_test(tlc_window_plugin_groups PluginTabs PluginTabs.cfg pass)
tlc_test(tlc_window_plugin_groups_cross_rejected PluginTabs PluginTabsCrossGroup.cfg invariant PROPERTY Grouped)
tlc_test(tlc_overlay_spec Overlay Overlay.cfg pass)
tlc_test(tlc_overlay_witness_act_name          WOverlayActName          WOverlayActName.cfg          invariant
         PROPERTY TypeOK)
tlc_test(tlc_overlay_witness_escape_keeps_keyed WOverlayEscapeKeepsKeyed WOverlayEscapeKeepsKeyed.cfg invariant
         PROPERTY KeyedOnlyVisible)
tlc_test(tlc_overlay_witness_show_unchecked    WOverlayShowUnchecked    WOverlayShowUnchecked.cfg    invariant
         PROPERTY UnkeyedIsChecked)
tlc_test(tlc_overlay_witness_hotkey_hides_unkeyed WOverlayHotkeyHidesUnkeyed WOverlayHotkeyHidesUnkeyed.cfg action
         PROPERTY HotkeyShows)
tlc_test(tlc_overlay_witness_hotkey_only_shows WOverlayHotkeyOnlyShows  WOverlayHotkeyOnlyShows.cfg  action
         PROPERTY HotkeyHides)
tlc_test(tlc_overlay_witness_escape_ignored    WOverlayEscapeIgnored    WOverlayEscapeIgnored.cfg    action
         PROPERTY EscapeHides)
tlc_test(tlc_overlay_witness_hide_while_active WOverlayHideWhileActive  WOverlayHideWhileActive.cfg  action
         PROPERTY NoHideWhileActive)
tlc_test(tlc_overlay_witness_hide_before_key   WOverlayHideBeforeKey    WOverlayHideBeforeKey.cfg    action
         PROPERTY NoHideBeforeKey)
tlc_test(tlc_overlay_witness_loss_kept         WOverlayLossKept         WOverlayLossKept.cfg         action
         PROPERTY LossHides)
tlc_test(tlc_overlay_witness_refused_kept      WOverlayRefusedKept      WOverlayRefusedKept.cfg      action
         PROPERTY RefusedShowHides)
tlc_test(tlc_overlay_witness_stranded          WOverlayStranded         WOverlayStranded.cfg         liveness)
tlc_test(tlc_overlay_witness_held_after_open   WOverlayHeldAfterOpen    WOverlayHeldAfterOpen.cfg    action
         PROPERTY HotkeyShows)
tlc_test(tlc_overlay_witness_hide_strands      WOverlayHideStrands      WOverlayHideStrands.cfg      action
         PROPERTY HideReturnsKeyboard)
tlc_test(tlc_overlay_witness_hide_steals       WOverlayHideSteals       WOverlayHideSteals.cfg       action
         PROPERTY HideKeepsOthers)
tlc_test(tlc_overlay_witness_recover_hidden    WOverlayRecoverHidden    WOverlayRecoverHidden.cfg    invariant
         PROPERTY NoKeyWhileHidden)
tlc_test(tlc_overlay_witness_switch_kept       WOverlaySwitchKept       WOverlaySwitchKept.cfg       invariant
         PROPERTY SwitchedIsHidden)
tlc_test(tlc_overlay_witness_switch_gives_back WOverlaySwitchGivesBack  WOverlaySwitchGivesBack.cfg  action
         PROPERTY SwitchKeepsKeyboard)
foreach(seed 1 2 3)
    tlc_test(tlc_overlay_trace_seed_${seed} OverlayTrace OverlayTrace.cfg pass OVERLAY SEED ${seed} STEPS 1000)
endforeach()
tlc_test(tlc_overlay_trace_faulty_hide_unkeyed_rejected OverlayTrace OverlayTrace.cfg invariant PROPERTY TraceMatches
         OVERLAY SEED 1 STEPS 1000 FAULTY hide-unkeyed)
tlc_test(tlc_overlay_trace_faulty_hotkey_hides_rejected OverlayTrace OverlayTrace.cfg invariant PROPERTY TraceMatches
         OVERLAY SEED 1 STEPS 1000 FAULTY hotkey-hides)
tlc_test(tlc_overlay_trace_faulty_strand_rejected OverlayTrace OverlayTrace.cfg invariant PROPERTY TraceMatches
         OVERLAY SEED 1 STEPS 1000 FAULTY strand)
# The switch that hides nothing is a step the spec cannot take (Switch hides a shown overlay): a deadlock.
tlc_test(tlc_overlay_trace_faulty_switch_kept_rejected OverlayTrace OverlayTrace.cfg deadlock
         OVERLAY SEED 1 STEPS 1000 FAULTY switch-kept)

# The client lock (ClientLock.tla): the whole state space, a witness per property, code traces, and faulty traces
# rejected.
tlc_test(tlc_client_lock_spec ClientLock ClientLock.cfg pass)
tlc_test(tlc_client_lock_witness_starts_unlocked WClientLockStartsUnlocked WClientLockStartsUnlocked.cfg invariant
         PROPERTY UnlockedByAuth)
tlc_test(tlc_client_lock_witness_stale_granted WClientLockStaleGranted WClientLockStaleGranted.cfg action
         PROPERTY UnlockOnlyByCurrent)
tlc_test(tlc_client_lock_witness_draws_prompting WClientLockDrawsPrompting WClientLockDrawsPrompting.cfg action
         PROPERTY ContentOnlyUnlocked)
tlc_test(tlc_client_lock_witness_input_while_locked WClientLockInputWhileLocked WClientLockInputWhileLocked.cfg action
         PROPERTY InputOnlyUnlocked)
tlc_test(tlc_client_lock_witness_relock_keeps_prompt WClientLockRelockKeepsPrompt WClientLockRelockKeepsPrompt.cfg
         action PROPERTY RelockLocks)
tlc_test(tlc_client_lock_witness_refusal_silent WClientLockRefusalSilent WClientLockRefusalSilent.cfg action
         PROPERTY RefusalSaysWhy)
tlc_test(tlc_client_lock_witness_idle_ignored WClientLockIdleIgnored WClientLockIdleIgnored.cfg action
         PROPERTY IdleLocks)
tlc_test(tlc_client_lock_witness_prompt_twice WClientLockPromptTwice WClientLockPromptTwice.cfg action
         PROPERTY PromptOnlyLocked)
tlc_test(tlc_client_lock_witness_prompt_lost WClientLockPromptLost WClientLockPromptLost.cfg liveness)
foreach(seed 1 2 3)
    tlc_test(tlc_client_lock_trace_seed_${seed} ClientLockTrace ClientLockTrace.cfg pass LOCKWALK SEED ${seed} STEPS 1000)
endforeach()
foreach(fault stale draw idle)
    tlc_test(tlc_client_lock_trace_faulty_${fault}_rejected ClientLockTrace ClientLockTrace.cfg invariant
             PROPERTY TraceMatches LOCKWALK SEED 1 STEPS 1000 FAULTY ${fault})
endforeach()
# The iOS glue over the lock (src/ios_lock.h, tests/model/ios_lock_walk.cpp): its traces, and its faulty ones rejected.
foreach(seed 1 2 3)
    tlc_test(tlc_ios_lock_trace_seed_${seed} ClientLockTrace ClientLockTrace.cfg pass IOSLOCKWALK SEED ${seed} STEPS 1000)
endforeach()
foreach(fault stale draw idle)
    tlc_test(tlc_ios_lock_trace_faulty_${fault}_rejected ClientLockTrace ClientLockTrace.cfg invariant
             PROPERTY TraceMatches IOSLOCKWALK SEED 1 STEPS 1000 FAULTY ${fault})
endforeach()

tlc_test(tlc_upload_order_queue_after_stop UploadOrder witnesses/WUploadQueueAfterStop.cfg invariant PROPERTY NoLateSend)
tlc_test(tlc_upload_order_spec UploadOrder UploadOrder.cfg pass)
tlc_test(tlc_upload_order_after_stop UploadOrder witnesses/WUploadAfterStop.cfg invariant PROPERTY NoLateSend)
tlc_test(tlc_upload_order_goal_first UploadOrder witnesses/WGoalBeforeUpload.cfg invariant PROPERTY InOrder)

# The prompt's pending attachments (PromptAttachments.tla, src/attachments.h): the whole state space, a reversed witness
# per property (a send that takes a loading attachment, one that drops it instead of carrying it over, a load that
# stages while locked, an upload put back out of paste order, a budget checked only as loads end), code traces, and
# faulty traces rejected.
tlc_test(tlc_prompt_attachments_spec PromptAttachments PromptAttachments.cfg pass)
tlc_test(tlc_prompt_attachments_witness_sends_loading WPromptAttachmentsSendsLoading
         witnesses/WPromptAttachmentsSendsLoading.cfg invariant PROPERTY OnlyReadySent)
tlc_test(tlc_prompt_attachments_witness_drops_at_send WPromptAttachmentsDropsAtSend
         witnesses/WPromptAttachmentsDropsAtSend.cfg invariant PROPERTY Conserved)
tlc_test(tlc_prompt_attachments_witness_stages_locked WPromptAttachmentsStagesLocked
         witnesses/WPromptAttachmentsStagesLocked.cfg action PROPERTY StagesOnlyUnlocked)
tlc_test(tlc_prompt_attachments_witness_restores_last WPromptAttachmentsRestoresLast
         witnesses/WPromptAttachmentsRestoresLast.cfg invariant PROPERTY InPasteOrder)
tlc_test(tlc_prompt_attachments_witness_budget_at_end WPromptAttachmentsBudgetAtEnd
         witnesses/WPromptAttachmentsBudgetAtEnd.cfg invariant PROPERTY WithinBudget)
foreach(seed 1 2 3)
    tlc_test(tlc_prompt_attachments_trace_seed_${seed} PromptAttachmentsTrace PromptAttachmentsTrace.cfg pass ATTACHWALK
             SEED ${seed} STEPS 1000)
endforeach()
foreach(fault sends-loading drops locked)
    tlc_test(tlc_prompt_attachments_trace_faulty_${fault}_rejected PromptAttachmentsTrace PromptAttachmentsTrace.cfg
             invariant PROPERTY TraceMatches ATTACHWALK SEED 1 STEPS 1000 FAULTY ${fault})
endforeach()

# /restart's handshake (ClientRestart.tla, src/client_restart.h): the whole state space, and a reversed witness per
# property: the old window that ends before the new one is up (no window), the one that takes the lock back from a
# new window still running (two writers), and the one with no deadline (a hung new window keeps the restart for good).
tlc_test(tlc_client_restart_spec ClientRestart ClientRestart.cfg pass)
tlc_test(tlc_client_restart_witness_exits_early WClientRestartExitsEarly WClientRestartExitsEarly.cfg invariant
         PROPERTY AlwaysAWindow)
tlc_test(tlc_client_restart_witness_reclaims_live WClientRestartReclaimsLive WClientRestartReclaimsLive.cfg invariant
         PROPERTY OneWriter)
tlc_test(tlc_client_restart_witness_no_deadline WClientRestartNoDeadline WClientRestartNoDeadline.cfg liveness)
# Its code traces (client_restart_walk: ClientRestart, the walk playing the ports, the new window and the clock), each a
# behaviour of ClientRestart.tla; and an ended port that does not wait for the stopped window (the lock taken back from
# one still running), and a poll port that reads a closed socket as "R" (the old window ends for a dead new one),
# rejected (a deadlock).
if(NEXUS_WINDOW_LOGIC)
    foreach(seed 1 2 3)
        tlc_test(tlc_client_restart_trace_seed_${seed} ClientRestartTrace ClientRestartTrace.cfg pass
                 SIMPLEWALK client_restart_walk DATA ClientRestartTraceData SEED ${seed} STEPS 400)
    endforeach()
    foreach(fault ended ready)
        tlc_test(tlc_client_restart_trace_faulty_${fault}_rejected ClientRestartTrace ClientRestartTrace.cfg deadlock
                 SIMPLEWALK client_restart_walk DATA ClientRestartTraceData SEED 1 STEPS 400 FAULTY ${fault})
    endforeach()
endif()

# Foreground-group synchronization between the background poll thread and the frame thread (src/terminal_watch.h,
# TerminalWatch.tla): the whole bounded state space with temporal liveness, a witness per property, code traces, and
# faulty ABA / stale-poll / exec-race traces rejected.
tlc_test(tlc_watch_spec TerminalWatch TerminalWatch.cfg pass)
tlc_test(tlc_watch_witness_aba               WWatchAba             WWatchAba.cfg             liveness)
tlc_test(tlc_watch_witness_exec_race         WWatchExecRace        WWatchExecRace.cfg        liveness)
tlc_test(tlc_watch_witness_one_way_seq       WWatchOneWaySeq       WWatchOneWaySeq.cfg       invariant
         PROPERTY SeqOrdered)
tlc_test(tlc_watch_witness_stale_remote      WWatchStaleRemote     WWatchStaleRemote.cfg     invariant
         PROPERTY RemoteMatchesGroup)
tlc_test(tlc_watch_witness_seq_rewinds       WWatchSeqRewinds      WWatchSeqRewinds.cfg      action
         PROPERTY SeqMonotone)
tlc_test(tlc_watch_witness_frame_drops_title WWatchFrameDropsTitle WWatchFrameDropsTitle.cfg action
         PROPERTY FrameSeesTitleGroup)
tlc_test(tlc_watch_witness_stale_poll        WWatchStalePoll       WWatchStalePoll.cfg       action
         PROPERTY PollNeverClobbersFrame)
tlc_test(tlc_watch_witness_frame_no_recheck  WWatchFrameNoRecheck  WWatchFrameNoRecheck.cfg  action
         PROPERTY OverlapAsksRecheck)
foreach(seed 1 2 3)
    tlc_test(tlc_watch_trace_seed_${seed} TerminalWatchTrace TerminalWatchTrace.cfg pass WATCHWALK SEED ${seed}
             STEPS 1000)
endforeach()
tlc_test(tlc_watch_trace_faulty_aba_rejected TerminalWatchTrace TerminalWatchTrace.cfg invariant PROPERTY TraceMatches
         WATCHWALK SEED 1 STEPS 1000 FAULTY aba)
tlc_test(tlc_watch_trace_faulty_stale_rejected TerminalWatchTrace TerminalWatchTrace.cfg invariant PROPERTY TraceMatches
         WATCHWALK SEED 1 STEPS 1000 FAULTY stale)
tlc_test(tlc_watch_trace_faulty_exec_rejected TerminalWatchTrace TerminalWatchTrace.cfg invariant PROPERTY TraceMatches
         WATCHWALK SEED 1 STEPS 1000 FAULTY exec)

# Several sessions of one AI (src/sync/tab_sessions.h, Mirror::show, awaitNew and awaitLoadShown): TabSessions.tla on four
# session ids, a witness per property (a receive that shows the AI's first session again, whatever was chosen; one that
# forgets the new session Command-N asked for; a closed session that gives way to the AI's first, not its neighbour; a
# receive that passes over the session Command-L loaded), code traces, and three faulty walks rejected (a deadlock
# each).
tlc_test(tlc_tab_sessions_spec TabSessions TabSessions.cfg pass)
tlc_test(tlc_tab_sessions_witness_first TabSessions witnesses/WTabSessionsFirst.cfg action PROPERTY ChoiceStays)
tlc_test(tlc_tab_sessions_witness_lost TabSessions witnesses/WTabSessionsLost.cfg action PROPERTY NewIsShown)
tlc_test(tlc_tab_sessions_witness_stuck TabSessions witnesses/WTabSessionsStuck.cfg action PROPERTY WaitEnds)
tlc_test(tlc_tab_sessions_witness_oldest TabSessions witnesses/WTabSessionsOldest.cfg action PROPERTY NeighbourShown)
# Command-W on the new page before its session came (CloseNew): with no other window making sessions, the closed page's
# session never shown, archived once, only it; witnesses: the wait kept (shown when it comes), the create forgotten
# (never archived), the archive sent at every state, an archived session given way to.
tlc_test(tlc_tab_sessions_own TabSessions TabSessionsOwn.cfg pass)
tlc_test(tlc_tab_sessions_witness_late TabSessions witnesses/WTabSessionsLate.cfg invariant PROPERTY NeverShowsClosed)
tlc_test(tlc_tab_sessions_witness_forget TabSessions witnesses/WTabSessionsForget.cfg action PROPERTY ArchiveSent)
tlc_test(tlc_tab_sessions_witness_again TabSessions witnesses/WTabSessionsAgain.cfg invariant PROPERTY ArchiveOnce)
tlc_test(tlc_tab_sessions_witness_show TabSessions witnesses/WTabSessionsShow.cfg invariant PROPERTY ShownNotArchived)
# Command-L on a session again after Command-W on its load's page (ReloadsClosed): the witness archives the closed
# load's session though the tab's page awaits it back.
tlc_test(tlc_tab_sessions_witness_rearchive TabSessions witnesses/WTabSessionsRearchive.cfg invariant
         PROPERTY LoadNotArchived)
# Command-N's opening prompt (Open, Type; sync::PageQueue): witnesses: the typed prompts sent before it, it sent again
# at a later state, a pick that sends one, a wait that ends with the session and sends none.
tlc_test(tlc_tab_sessions_witness_early TabSessions witnesses/WTabSessionsEarly.cfg invariant PROPERTY OpeningFirst)
tlc_test(tlc_tab_sessions_witness_twice TabSessions witnesses/WTabSessionsTwice.cfg invariant PROPERTY OpeningOnce)
tlc_test(tlc_tab_sessions_witness_pickopens TabSessions witnesses/WTabSessionsPickOpens.cfg invariant
         PROPERTY OpeningOnlyNew)
tlc_test(tlc_tab_sessions_witness_noopening TabSessions witnesses/WTabSessionsNoOpening.cfg action PROPERTY OpeningSent)
# Command-L's load (Load; Mirror::awaitLoadShown): one create or load of the tab's out at a time, a load pressed while
# one is out shown at once and sent once it is answered, nothing entered on a page left lost, and every press answered
# under fair service (TabSessionsLive.cfg, a small instance: liveness); witnesses: a receive that passes over the
# session loaded, a load sent at once beside a create, a load that drops what was entered on the page it left, a
# deferred load never sent.
tlc_test(tlc_tab_sessions_witness_unseen TabSessions witnesses/WTabSessionsUnseen.cfg action PROPERTY LoadShown)
tlc_test(tlc_tab_sessions_witness_eager TabSessions witnesses/WTabSessionsEager.cfg invariant PROPERTY OneCreateOut)
tlc_test(tlc_tab_sessions_witness_losetyped TabSessions witnesses/WTabSessionsLoseTyped.cfg action PROPERTY NoTypedLost)
tlc_test(tlc_tab_sessions_live TabSessions TabSessionsLive.cfg pass)
tlc_test(tlc_tab_sessions_witness_stall TabSessions witnesses/WTabSessionsStall.cfg liveness)
# Seed 3 never settles a Command-N page with a typed prompt behind the opening, even in 2000 steps (the walk's own
# coverage check refuses it, on main as of 2026-12-08); seed 4 does, as 5-8 do.
foreach(seed 1 2 4)
    tlc_test(tlc_tab_sessions_trace_seed_${seed} TabSessionsTrace TabSessionsTrace.cfg pass
             SIMPLEWALK tab_sessions_walk DATA TabSessionsTraceData SEED ${seed} STEPS 1000)
endforeach()
foreach(fault new first load)
    tlc_test(tlc_tab_sessions_trace_faulty_${fault}_rejected TabSessionsTrace TabSessionsTrace.cfg deadlock
             SIMPLEWALK tab_sessions_walk DATA TabSessionsTraceData SEED 1 STEPS 1000 FAULTY ${fault})
endforeach()

# The helper that reads a Windows terminal tab's foreground process inside WSL2 (src/wsl_foreground.h,
# WslForeground.tla): the spec on three requests across three launches, a witness per property (a helper kept past its
# deadline, whose late answer is taken for the next request; a request before "ready"), code traces, and a walk that
# keeps the ended helper's pipes rejected (a deadlock).
tlc_test(tlc_wsl_foreground_spec WslForeground WslForeground.cfg pass)
tlc_test(tlc_wsl_foreground_witness_keeps_late_helper WslForeground witnesses/WWslKeepsLateHelper.cfg invariant
         PROPERTY AnswerIsAsked)
tlc_test(tlc_wsl_foreground_witness_ask_before_ready WslForeground witnesses/WWslAskBeforeReady.cfg invariant
         PROPERTY AskOnlyReady)
foreach(seed 1 2 3)
    tlc_test(tlc_wsl_foreground_trace_seed_${seed} WslForegroundTrace WslForegroundTrace.cfg pass
             SIMPLEWALK wsl_foreground_walk DATA WslForegroundTraceData SEED ${seed} STEPS 600)
endforeach()
tlc_test(tlc_wsl_foreground_trace_faulty_keep_rejected WslForegroundTrace WslForegroundTrace.cfg deadlock
         SIMPLEWALK wsl_foreground_walk DATA WslForegroundTraceData SEED 1 STEPS 600 FAULTY keep)

# Where the device's ssh key is kept (src/link/device_key_store.h, DeviceKeyMigration.tla): the spec from a fresh
# install and from an older build's key file, with the app ending, the Keychain locking, an add lost and a file that
# will not go; a witness per safety property it guards (a locked Keychain taken for an empty one makes a key over the
# one kept; a file removed without reading the Keychain's copy back loses the key); code traces of the real
# keepDeviceKey; and a walk whose Keychain answers "no item" when locked rejected (a deadlock).
tlc_test(tlc_device_key_spec DeviceKeyMigration DeviceKeyMigration.cfg pass)
tlc_test(tlc_device_key_witness_regenerates DeviceKeyMigration witnesses/WDeviceKeyRegenerates.cfg invariant
         PROPERTY NeverMakeOverKey)
tlc_test(tlc_device_key_witness_removes_unverified DeviceKeyMigration witnesses/WDeviceKeyRemovesUnverified.cfg
         invariant PROPERTY KeyKept)
foreach(seed 1 2 3 4 5 6)
    tlc_test(tlc_device_key_trace_seed_${seed} DeviceKeyMigrationTrace DeviceKeyMigrationTrace.cfg pass
             SIMPLEWALK device_key_walk DATA DeviceKeyMigrationTraceData SEED ${seed} STEPS 150)
endforeach()
tlc_test(tlc_device_key_trace_faulty_regenerate_rejected DeviceKeyMigrationTrace DeviceKeyMigrationTrace.cfg deadlock
         SIMPLEWALK device_key_walk DATA DeviceKeyMigrationTraceData SEED 1 STEPS 150 FAULTY regenerate)

# The secret dialog (docs/secrets.md): Secrets.tla on its small instances (MCSecretsBad: a paste not of a token's
# shape and a failing disk), every property, and a witness per
# property, per commit (each a second or two); its four larger instances nightly (MCSecretsTwo.cfg took 7 s of the
# model job's 2 minutes; MCSecretsBadTwo.cfg, two requests, 57 s, past the per-commit cap). Bound to the code by trace checks: tests/sync's secrets_walk, tlc_secrets_trace_*.
tlc_test(tlc_secrets_spec      MCSecrets MCSecrets.cfg      pass WORKERS 8 SHARD)
tlc_test(tlc_secrets_spec_one  MCSecrets MCSecretsOne.cfg   pass NIGHTLY)
tlc_test(tlc_secrets_spec_two  MCSecrets MCSecretsTwo.cfg   pass WORKERS 4 NIGHTLY)
tlc_test(tlc_secrets_spec_wide  MCSecrets MCSecretsWide.cfg  pass WORKERS 8 NIGHTLY CAP 600)
tlc_test(tlc_secrets_spec_mixed MCSecrets MCSecretsMixed.cfg pass WORKERS 8 NIGHTLY CAP 600)
tlc_test(tlc_secrets_witness_reply_carries_value WSecReplyCarriesValue WSecReplyCarriesValue.cfg invariant
         PROPERTY NoSecretToAsker)
tlc_test(tlc_secrets_witness_transcript_value WSecTranscriptValue WSecTranscriptValue.cfg invariant
         PROPERTY NoSecretInTranscript)
tlc_test(tlc_secrets_witness_log_value      WSecLogValue      WSecLogValue.cfg      invariant PROPERTY NoSecretInLog)
tlc_test(tlc_secrets_witness_relay_to_windows WSecRelayToWindows WSecRelayToWindows.cfg invariant
         PROPERTY NoSecretToWindows)
tlc_test(tlc_secrets_witness_store_twice    WSecStoreTwice    WSecStoreTwice.cfg    invariant PROPERTY AtMostOneStored)
tlc_test(tlc_secrets_witness_late_stored    WSecLateStored    WSecLateStored.cfg    action    PROPERTY ClosedStaysClosed)
tlc_test(tlc_secrets_witness_ids_reused     WSecIdsReused     WSecIdsReused.cfg     action    PROPERTY ClosedStaysClosed)
tlc_test(tlc_secrets_witness_two_open       WSecTwoOpen       WSecTwoOpen.cfg       invariant PROPERTY OneOpenPerAccount)
# Two requests and a failing disk, per commit: an ask beside a held value must be refused busy (541 states).
tlc_test(tlc_secrets_witness_busy_ignores_held WSecBusyIgnoresHeld WSecBusyIgnoresHeld.cfg invariant
         PROPERTY OneOpenPerAccount)
tlc_test(tlc_secrets_witness_reply_twice    WSecReplyTwice    WSecReplyTwice.cfg    invariant PROPERTY AnsweredOnce)
tlc_test(tlc_secrets_witness_no_client_opens WSecNoClientOpens WSecNoClientOpens.cfg action   PROPERTY AskNeedsTaker)
tlc_test(tlc_secrets_witness_no_timeout     WSecNoTimeout     WSecNoTimeout.cfg     liveness)
tlc_test(tlc_secrets_witness_dialog_stays   WSecDialogStays   WSecDialogStays.cfg   liveness)
tlc_test(tlc_secrets_spec_bad  MCSecrets MCSecretsBad.cfg   pass)
tlc_test(tlc_secrets_spec_bad_two MCSecrets MCSecretsBadTwo.cfg pass WORKERS 4 NIGHTLY CAP 600)
tlc_test(tlc_secrets_witness_drop_on_failure WSecDropOnFailure WSecDropOnFailure.cfg invariant
         PROPERTY ReceivedNeverDropped)
tlc_test(tlc_secrets_witness_late_after_deadline WSecLateAfterDeadline WSecLateAfterDeadline.cfg invariant
         PROPERTY ReceivedNeverDropped)
tlc_test(tlc_secrets_witness_stored_before_durable WSecStoredBeforeDurable WSecStoredBeforeDurable.cfg invariant
         PROPERTY StoredOnlyDurable)
tlc_test(tlc_secrets_witness_malformed_stored WSecMalformedStored WSecMalformedStored.cfg invariant
         PROPERTY NoMalformedStored)
tlc_test(tlc_secrets_witness_held_never_retried WSecHeldNeverRetried WSecHeldNeverRetried.cfg liveness)
tlc_test(tlc_secrets_witness_retire_silent WSecRetireSilent WSecRetireSilent.cfg action PROPERTY RetiredIsSaid)
# Where nexus_secrets exec takes each value (tools/secrets/store_exec.go): the server login's store, then the calling
# AI's own vault for a name the store lacks, never another AI's; every handed value redacted. SecretsExecSource.tla on
# two AIs and two names (416 states, under a second), its reversed witnesses, and the positive one (a vault value is
# handed). Bound to the code by tools/secrets/store_exec_vault_test.go.
tlc_test(tlc_secrets_exec_source SecretsExecSource SecretsExecSource.cfg pass)
tlc_test(tlc_secrets_exec_witness_any_vault  WSecExecAnyVault  witnesses/WSecExecAnyVault.cfg  invariant PROPERTY OwnVaultOnly)
tlc_test(tlc_secrets_exec_witness_vault_first WSecExecVaultFirst witnesses/WSecExecVaultFirst.cfg invariant PROPERTY StoreFirst)
tlc_test(tlc_secrets_exec_witness_unredacted WSecExecVaultUnredacted witnesses/WSecExecVaultUnredacted.cfg invariant
         PROPERTY NoValueReturned)
tlc_test(tlc_secrets_exec_witness_ask_all    WSecExecAskAll    witnesses/WSecExecAskAll.cfg    invariant PROPERTY VaultAskedOnlyForLacked)
tlc_test(tlc_secrets_exec_witness_reached    WSecExecVaultReached witnesses/WSecExecVaultReached.cfg invariant PROPERTY VaultNeverHanded)

# The Tailscale shim's node lifecycle (src/tailscale/lifecycle, models/Tailscale.tla): the spec on its small instance,
# every property (its environment comes to rest once every node is closed, hence NODEADLOCK); each reversed witness
# rejected; the code's walks checked against the spec over several seeds; and each of the walk's faults rejected.
# nexus_reserve's ledger (tools/reserve/main.go transition): slots are the number to take, and each answer's free count is
# the truth; the two reversed witnesses are the admission that ignored the count and the free count by holders.
tlc_test(tlc_reserve_spec Reserve Reserve.cfg pass)
tlc_test(tlc_reserve_witness_one_slot Reserve witnesses/WReserveOneSlot.cfg invariant PROPERTY WithinCapacity)
tlc_test(tlc_reserve_witness_count_holders Reserve witnesses/WReserveCountHolders.cfg invariant PROPERTY SaidTrue)

# nexus_sprint never acts as an AI without the AI asking, and keeps the hook the AI made across a new bus hook
# (tools/sprint/main.go call and rehook.go, models/SprintHook.tla): the spec; the five reversed witnesses, the helper
# before 2026-12-01 that hooked the AI in on "hook in first" (OnlyTheAIHooks, and UnhookStays: it hooked an AI in again
# after its own unhook) and the server before 2026-12-01 that lost the AI's hook with every new bus hook
# (HookSurvivesRestart), and the server before 2026-12-03 that ran the rehook at each claim of a refused inbox
# (RehookOnlyOnLiveHook), and the rehook before 2027-01-02 that was not run again after another row's write came first
# (HookSurvivesRestart); the code's walk checked against the spec over several seeds; and its three faulty walks rejected.
tlc_test(tlc_sprint_hook_spec SprintHook SprintHook.cfg pass)
tlc_test(tlc_sprint_hook_witness_auto SprintHook witnesses/WSprintHookAuto.cfg action PROPERTY OnlyTheAIHooks)
tlc_test(tlc_sprint_hook_witness_unhook SprintHook witnesses/WSprintHookUnhook.cfg action PROPERTY UnhookStays)
tlc_test(tlc_sprint_hook_witness_norehook SprintHook witnesses/WSprintHookNoRehook.cfg invariant PROPERTY HookSurvivesRestart)
tlc_test(tlc_sprint_hook_witness_loop SprintHook witnesses/WSprintHookLoop.cfg action PROPERTY RehookOnlyOnLiveHook)
tlc_test(tlc_sprint_hook_witness_once SprintHook witnesses/WSprintHookOnce.cfg invariant PROPERTY HookSurvivesRestart)
foreach(seed 1 2 3)
    tlc_test(tlc_sprint_hook_trace_seed_${seed} SprintHookTrace SprintHookTrace.cfg pass SEED ${seed} STEPS 600 SPRINTWALK)
endforeach()
tlc_test(tlc_sprint_hook_trace_faulty_autohook_rejected SprintHookTrace SprintHookTrace.cfg deadlock SEED 1 STEPS 600
         SPRINTWALK FAULTY autohook)
tlc_test(tlc_sprint_hook_trace_faulty_norehook_rejected SprintHookTrace SprintHookTrace.cfg deadlock SEED 1 STEPS 600
         SPRINTWALK FAULTY norehook)
tlc_test(tlc_sprint_hook_trace_faulty_once_rejected SprintHookTrace SprintHookTrace.cfg deadlock SEED 1 STEPS 600
         SPRINTWALK FAULTY once)

tlc_test(tlc_tailscale_spec Tailscale MCTailscale.cfg pass WORKERS 8 SHARD NODEADLOCK)
tlc_test(tlc_tailscale_spec_keys Tailscale MCTailscaleKeys.cfg pass WORKERS 8 SHARD NODEADLOCK)
tlc_test(tlc_tailscale_spec_certs Tailscale MCTailscaleCerts.cfg pass WORKERS 8 SHARD NODEADLOCK)
tlc_test(tlc_tailscale_witness_ready_without_peers Tailscale witnesses/WTsReadyWithoutPeers.cfg invariant NODEADLOCK
         PROPERTY ReadyHasPeers)
tlc_test(tlc_tailscale_witness_url_kept Tailscale witnesses/WTsURLKept.cfg invariant NODEADLOCK
         PROPERTY URLOnlyInNeedsLogin)
tlc_test(tlc_tailscale_witness_closed_runs Tailscale witnesses/WTsClosedRuns.cfg invariant NODEADLOCK
         PROPERTY ClosedNeverRunning)
tlc_test(tlc_tailscale_witness_table_ignores Tailscale witnesses/WTsTableIgnores.cfg invariant NODEADLOCK
         PROPERTY OneNodePerDir)
tlc_test(tlc_tailscale_witness_no_relogin Tailscale witnesses/WTsNoRelogin.cfg liveness NODEADLOCK)
tlc_test(tlc_tailscale_witness_poll_ignored Tailscale witnesses/WTsPollIgnored.cfg liveness NODEADLOCK)
tlc_test(tlc_tailscale_witness_cert_ignored Tailscale witnesses/WTsCertIgnored.cfg invariant NODEADLOCK
         PROPERTY CertNeverReady)
tlc_test(tlc_tailscale_witness_stale_applied Tailscale witnesses/WTsStaleApplied.cfg invariant NODEADLOCK
         PROPERTY ReadyAfterMap)
tlc_test(tlc_tailscale_witness_cert_sticky Tailscale witnesses/WTsCertSticky.cfg invariant NODEADLOCK
         PROPERTY CertFailWhileDown)
# Orders recorded from the real shim against the test control server: each must be a behaviour of the model's Next,
# its world included (TailscaleOrders.tla: OrderNotReached violated means the model produces the whole order).
foreach(order restart authkey cert starting)
    tlc_test(tlc_tailscale_order_${order} TailscaleOrders TailscaleOrders_${order}.cfg invariant NODEADLOCK
             PROPERTY OrderNotReached)
endforeach()
foreach(seed 1 2 3 4 5)
    tlc_test(tlc_tailscale_trace_seed_${seed} TailscaleTrace TailscaleTrace.cfg pass SEED ${seed} STEPS 1000 TSWALK)
endforeach()
# Seed 3 reaches every fault where it shows (the stale one needs a map from the login before to arrive after the new
# login's sign-in finished; the down one needs the poll to close on a ready node).
foreach(fault ready url close table down stale sticky)
    tlc_test(tlc_tailscale_trace_faulty_${fault}_rejected TailscaleTrace TailscaleTrace.cfg deadlock SEED 3 STEPS 1000
             TSWALK FAULTY ${fault})
endforeach()

# In-app sign-in (docs/secrets.md "Sign-in"): SignIn.tla on three small instances, distinct states measured on a
# bench with four workers (MCSignInOne.cfg, one window on another machine, every property: 3,585 states, 3 s;
# MCSignInTwo.cfg, one window on each machine, its safety: 371,722 states, 10 s, and its liveness nightly as
# MCSignInTwoLive.cfg, 45 s; MCSignInGate.cfg, one window on another machine with two flows, its safety: 924,850
# states, 21 s; each measured 2026-12-03 with the refused set), and its reversed witnesses, each rejected by the rule
# it breaks (WSignInStrayHostile.cfg passes: a gate that sends anything up is still met by the server's own check;
# WSignInNoMatchCheck.cfg, the same gate met by a server that checks all but the callback's state, is rejected).
# MCSignInRestartLoss.cfg, one remote window, two logins and two flows, a lost login and a restart, its safety:
# 160,334 states, 5 s; with the disk failing once and its liveness,
# nightly as MCSignInRestartLossLive.cfg: 450,544 states, 3 min. MCSignIn.cfg (two flows, a restart, a lost login) is
# a bench run, not a test: an earlier form of the model was past 14 million states in 30 minutes on four workers,
# unfinished. Bound to the code by trace checks: tests/sync's signin_walk, tlc_signin_trace_*.
tlc_test(tlc_signin_spec_one MCSignIn MCSignInOne.cfg pass)
tlc_test(tlc_signin_spec_two MCSignIn MCSignInTwo.cfg pass WORKERS 8 SHARD)
tlc_test(tlc_signin_spec_two_live MCSignIn MCSignInTwoLive.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_signin_spec_restart_loss MCSignIn MCSignInRestartLoss.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_signin_spec_restart_loss_live MCSignIn MCSignInRestartLossLive.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_signin_spec_gate MCSignIn MCSignInGate.cfg pass WORKERS 8 SHARD)
tlc_test(tlc_signin_witness_gate_taken WSignInGateTaken WSignInGateTaken.cfg invariant PROPERTY GateForEveryPage)
tlc_test(tlc_signin_witness_late_dropped WSignInLateDropped WSignInLateDropped.cfg invariant PROPERTY EveryPrintTaken)
tlc_test(tlc_signin_witness_claim_starts WSignInClaimStarts WSignInClaimStarts.cfg invariant
         PROPERTY OneProcessPerAccount)
tlc_test(tlc_signin_witness_stray_forwards WSignInStrayForwards WSignInStrayForwards.cfg invariant
         PROPERTY GateForwardsOnlyMatching)
tlc_test(tlc_signin_witness_stray_hostile WSignInStrayForwards WSignInStrayHostile.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_signin_witness_replay_any WSignInStrayForwards WSignInReplayAny.cfg invariant
         PROPERTY CallbackOnlyMatching)
tlc_test(tlc_signin_witness_no_match_check WSignInStrayForwards WSignInNoMatchCheck.cfg invariant
         PROPERTY CallbackOnlyMatching)
tlc_test(tlc_signin_witness_drop_token WSignInDropToken WSignInDropToken.cfg invariant PROPERTY TokenNeverDropped)
tlc_test(tlc_signin_witness_ask_kept WSignInAskKept WSignInAskKept.cfg invariant PROPERTY NoAskWhenSignedIn)
tlc_test(tlc_signin_witness_token_in_log WSignInTokenInLog WSignInTokenInLog.cfg invariant PROPERTY NoTokenInLog)
tlc_test(tlc_signin_witness_no_timeout WSignInNoTimeout WSignInNoTimeout.cfg liveness)
tlc_test(tlc_signin_witness_need_twice WSignInNeedTwice WSignInNeedTwice.cfg invariant PROPERTY OneFlowPerAccount)
# A flow minted at a start for an account no vendor refused in this run (the sign-in card after every restart).
tlc_test(tlc_signin_witness_need_unrefused WSignInNeedUnrefused WSignInNeedUnrefused.cfg action
         PROPERTY NeedOnlyAfterRefusal)
tlc_test(tlc_signin_witness_expired_keeps WSignInExpiredKeeps WSignInExpiredKeeps.cfg invariant
         PROPERTY ProcessHasItsFlow)

# Sign-in by a pasted code from any window (SignInPaste.tla; Antigravity): MCSignInPaste.cfg, two windows, one on
# another machine, and a stray code; MCSignInPasteRestart.cfg, one remote window across two flows and a restart; both
# every property. Both together (two windows, two flows, a restart: its safety alone) is a bench run, not a test: past
# 15.9 million distinct states in ten minutes on four workers, unfinished.
# MCSignInPasteRemote.cfg is reachability: one window, on another machine, must sign the account in (NeverSignedIn
# violated), and the reversed witness WSignInPasteLocalOnly (only a window on the server's machine may claim, as with
# the loopback page before) must not. The other witnesses each break one rule of SignInDesk::code and are rejected by
# it. Bound to the code by trace checks: tests/sync's signin_paste_walk, tlc_signin_paste_trace_*.
tlc_test(tlc_signin_paste_spec SignInPaste MCSignInPaste.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_signin_paste_spec_restart SignInPaste MCSignInPasteRestart.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_signin_paste_remote_signs_in SignInPaste MCSignInPasteRemote.cfg invariant PROPERTY NeverSignedIn)
tlc_test(tlc_signin_paste_witness_local_only WSignInPasteLocalOnly witnesses/WSignInPasteLocalOnly.cfg pass)
# Claude's sign-in from any window (SignInPaste.tla with Listens; docs/secrets.md "Sign-in from another machine"):
# MCSignInPasteClaude.cfg, a window on the server's machine and one on another, a stray code or callback, every
# property and one answer per flow (nightly, beside MCSignInPaste.cfg); MCSignInPasteClaudeRemote.cfg, reachability:
# one remote window signs the account in (NeverSignedIn violated), where the reversed witness
# WSignInPasteClaudeGateOnly (the gate alone, the old design) never does; WSignInPasteClaudeBoth (a code taken after
# the redirect, a redirect after the code) must break OneAnswerPerFlow.
tlc_test(tlc_signin_paste_claude_spec SignInPaste MCSignInPasteClaude.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_signin_paste_claude_remote_signs_in SignInPaste MCSignInPasteClaudeRemote.cfg invariant
         PROPERTY NeverSignedIn)
tlc_test(tlc_signin_paste_claude_witness_gate_only WSignInPasteClaudeGateOnly witnesses/WSignInPasteClaudeGateOnly.cfg
         pass)
tlc_test(tlc_signin_paste_claude_witness_both WSignInPasteClaudeBoth witnesses/WSignInPasteClaudeBoth.cfg invariant
         PROPERTY OneAnswerPerFlow)
# Grok's and Muse's sign-in from any window (SignInPaste.tla with Device; docs/secrets.md "Sign-in from another
# machine"): MCSignInPasteDevice.cfg, a window on the server's machine and one on another, a stray code, every property
# and no code ever reaching a device flow (nightly); MCSignInPasteDeviceRemote.cfg, reachability: the remote window
# approves on the vendor's page and signs the account in (NeverSignedIn violated), where the reversed witness
# WSignInPasteDeviceLocalOnly (only a window on the server's machine may claim, the old design) never does.
tlc_test(tlc_signin_paste_device_spec SignInPaste MCSignInPasteDevice.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_signin_paste_device_remote_signs_in SignInPaste MCSignInPasteDeviceRemote.cfg invariant
         PROPERTY NeverSignedIn)
tlc_test(tlc_signin_paste_device_witness_local_only WSignInPasteLocalOnly witnesses/WSignInPasteDeviceLocalOnly.cfg
         pass)
# Codex's sign-in from any window (SignInPaste.tla with DeviceOff): MCSignInPasteCodex.cfg, a window on the server's
# machine and one on another, every property and DeviceOnlyOffMachine (nightly); MCSignInPasteCodexRemote.cfg, a remote
# window signs the account in (NeverSignedIn violated), where the reversed witness WSignInPasteCodexNoFlag (a server
# that ignores the claim's flag, the browser flow always) never does; WSignInPasteCodexAlwaysOff (a window that always
# says it is off) must break DeviceOnlyOffMachine.
tlc_test(tlc_signin_paste_codex_spec SignInPaste MCSignInPasteCodex.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_signin_paste_codex_remote_signs_in SignInPaste MCSignInPasteCodexRemote.cfg invariant
         PROPERTY NeverSignedIn)
tlc_test(tlc_signin_paste_codex_witness_no_flag WSignInPasteCodexNoFlag witnesses/WSignInPasteCodexNoFlag.cfg pass)
tlc_test(tlc_signin_paste_codex_witness_always_off WSignInPasteCodexAlwaysOff witnesses/WSignInPasteCodexAlwaysOff.cfg
         invariant PROPERTY DeviceOnlyOffMachine)
tlc_test(tlc_signin_paste_witness_any_window WSignInPasteAnyWindow witnesses/WSignInPasteAnyWindow.cfg invariant
         PROPERTY CodeOnlyFromHolder)
tlc_test(tlc_signin_paste_witness_twice WSignInPasteTwice witnesses/WSignInPasteTwice.cfg invariant
         PROPERTY OneCodePerFlow)
tlc_test(tlc_signin_paste_witness_unasked WSignInPasteUnasked witnesses/WSignInPasteUnasked.cfg invariant
         PROPERTY CodeOnlyWhenAsked)

# The local account selection preview. FrameHost's real callbacks and emitted link actions are checked on macOS.
tlc_test(tlc_window_account_picker_spec AccountPicker AccountPicker.cfg pass NIGHTLY)
tlc_test(tlc_window_account_picker_preview_rejected AccountPicker witnesses/WPickerPreviewSends.cfg invariant PROPERTY OnlyConfirmationSends)
tlc_test(tlc_window_account_picker_stale_rejected AccountPicker witnesses/WPickerStaleSession.cfg invariant PROPERTY LiveBinding)
# The sign-in card highlights the account a sign-in runs for, never the session's old one (Glenn, 2026-12-01).
tlc_test(tlc_window_account_picker_old_focus_rejected AccountPicker witnesses/WPickerOldFocus.cfg action PROPERTY FocusOnSignIn)
tlc_test(tlc_window_account_picker_focus AccountPicker AccountPickerFocus.cfg pass)
# The window's account state for a conversation (models/WindowLogin.tla, src/frame_host.cpp startLogin, settleLogin,
# activateSignIn, switchAccount and pollLink): a switch only to an account the server says is signed in, one in flight,
# a pending sign-in always on a live flow, nothing held over a lost link, and no switch waited for once every action is
# answered or cut. The spec per commit (three actions, two flows; four and three in the nightly's
# window-login-full shard), and a reversed witness per rule: the window before 2026-12-01 twice (a
# reopened sign-in that outlived its flow and switched later; a cut switch waited for), a settle that switches over
# one in flight, a menu pick that does not check sign-in, a lost link that keeps the sign-in, a card whose signed-in
# row sent nothing (the window before 2026-12-04), and a deliberate pick left pending after a refusal. Bound to FrameHost by
# tests/window/window_login_walk.cpp (macOS: the nightly's model-window).
# What a press shows ahead of the server (models/PressedLook.tla, src/frame_host.cpp cursorShown, settlePressed, submit):
# grey only from the server's idle, a pressed send never grey and gone once the server holds it, a pressed goal cleared
# on a refusal or an AI left idle without it. The spec per commit (four actions, two answers), and a reversed witness
# per rule: the first version of PR 721 (a stop shown idle from the press), a goal kept past its refusal, a sent bubble
# kept past the server's state. Bound to FrameHost by tests/window/pressed_look_walk.cpp.
tlc_test(tlc_pressed_look_spec PressedLook PressedLook.cfg pass WORKERS 4)
# Command-N's page: the AI shown at work until its create is answered; witnesses: the old session's look on the page,
# the loading look kept past the answer.
foreach(row "stop_grey;StopGrey;GreyFromServerIdle" "goal_sticky;GoalSticky;GoalClears"
            "send_stays;SendStays;PressEndsWhenHeld" "pending_grey;PendingGrey;PendingIsActive"
            "pending_stays;PendingStays;PendingEndsWhenHeard")
    list(GET row 0 name)
    list(GET row 1 cfg)
    list(GET row 2 property)
    tlc_test(tlc_pressed_look_witness_${name} PressedLook witnesses/WPressed${cfg}.cfg invariant PROPERTY ${property})
endforeach()
tlc_test(tlc_window_login_spec WindowLogin WindowLogin.cfg pass WORKERS 4)
tlc_test(tlc_window_login_spec_full WindowLogin WindowLoginFull.cfg pass WORKERS 8 SHARD)
foreach(row "reopen;Reopen;FlowLive" "stuck_cut;StuckCut;SelectionSettles" "double;Double;OneSwitchInFlight"
            "blind;Blind;SwitchOnTruth" "keep;Keep;LostHoldsNothing" "card_login;CardLogin;ChoiceSwitches"
            "ignore;Ignore;PickSettles")
    list(GET row 0 name)
    list(GET row 1 cfg)
    list(GET row 2 property)
    tlc_test(tlc_window_login_witness_${name} WindowLogin witnesses/WLogin${cfg}.cfg invariant PROPERTY ${property})
endforeach()
# A conversation's login switch (models/LoginSwitch.tla): it moves only once the new sign-in succeeds, and no driver
# runs on a deleted login; its reversed witnesses, the move-first picker and a sign-out that leaves the driver.
# Renewal.tla (models/Renewal.tla): a verified Claude login's renewal, at the level of its files (the store, its
# temporary file, the write-ahead journal), with two renewer runs cut at every step and an endpoint that rotates and
# ends the login on a reuse. Each reversed witness is a bug we had or nearly had (the model's header names them).
tlc_test(tlc_renewal_spec Renewal Renewal.cfg pass WORKERS 4)
tlc_test(tlc_renewal_double_use_rejected Renewal witnesses/WRenewalDoubleUse.cfg invariant PROPERTY PresentedAtMostTwice)
tlc_test(tlc_renewal_retry_lost_rejected Renewal witnesses/WRenewalRetryLost.cfg invariant PROPERTY PresentedAtMostTwice)
tlc_test(tlc_renewal_under_turn_rejected Renewal witnesses/WRenewalUnderTurn.cfg invariant PROPERTY NoTurnBroken)
tlc_test(tlc_renewal_use_before_save_rejected Renewal witnesses/WRenewalUseBeforeSave.cfg invariant
         PROPERTY SavedNotOlder)
tlc_test(tlc_renewal_send_first_rejected Renewal witnesses/WRenewalSendFirst.cfg invariant PROPERTY PresentedAtMostTwice)
tlc_test(tlc_renewal_third_send_rejected Renewal witnesses/WRenewalThirdSend.cfg invariant PROPERTY PresentedAtMostTwice)
tlc_test(tlc_renewal_after_save_rejected Renewal witnesses/WRenewalAfterSave.cfg invariant PROPERTY NeverAfterSuccessor)
tlc_test(tlc_renewal_no_guard_rejected Renewal witnesses/WRenewalNoGuard.cfg invariant PROPERTY PresentedAtMostTwice)
tlc_test(tlc_renewal_refused_again_rejected Renewal witnesses/WRenewalRefusedAgain.cfg invariant
         PROPERTY OneSendAfterUnknown)
# The code bound to it: tests/server/renewal_walk.py runs the real helper's renew and access (cut in forked children),
# and TLC checks each trace; the faulty walk (the helper as it was: its own unfinished renewal no bar to sending again)
# must be rejected.
# Each trace takes 5 s or more on a CI runner (walk and TLC): seed 4 (an upgrade with an older helper's spent stage,
# then resends, cuts and sign-ins) runs per commit, the other starts nightly.
tlc_test(tlc_renewal_trace_seed_4 RenewalTrace RenewalTrace.cfg pass PYWALK
         PYSCRIPT tests/server/renewal_walk.py DATA RenewalTraceData SEED 4 STEPS 400)
foreach(seed 1 2 3)
    tlc_test(tlc_renewal_trace_seed_${seed} RenewalTrace RenewalTrace.cfg pass PYWALK NIGHTLY
             PYSCRIPT tests/server/renewal_walk.py DATA RenewalTraceData SEED ${seed} STEPS 400)
endforeach()
tlc_test(tlc_renewal_trace_faulty_resend_rejected RenewalTrace RenewalTrace.cfg deadlock PYWALK
         PYSCRIPT tests/server/renewal_walk.py DATA RenewalTraceData SEED 1 STEPS 400 FAULTY resend)
tlc_test(tlc_login_switch_spec LoginSwitch LoginSwitch.cfg pass)
tlc_test(tlc_login_switch_before_sign_in_rejected LoginSwitch witnesses/WSwitchBeforeSignIn.cfg invariant
         PROPERTY SwitchLandsSignedIn)
tlc_test(tlc_login_switch_sign_in_as_misfiled_rejected LoginSwitch witnesses/WSignInAsMisfiled.cfg invariant
         PROPERTY LoginIsItsAccounts)
tlc_test(tlc_login_switch_logout_keeps_driver_rejected LoginSwitch witnesses/WLogoutKeepsDriver.cfg invariant
         PROPERTY DriverOnSignedIn)
# Bound to the code: the hub's walks (login_switch_walk: claims of signed-in and unsigned accounts from both sessions,
# sign-ins that succeed and fail, drivers started and retired, /logout), each a behaviour of the spec; the move-first
# picker, a sign-out that leaves the driver, and a refused browser login left on disk are rejected.
foreach(seed 1 2 3)
    tlc_test(tlc_login_switch_trace_seed_${seed} LoginSwitchTrace LoginSwitchTrace.cfg pass
             SIMPLEWALK login_switch_walk DATA LoginSwitchTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault move-first keep-driver keep-refused)
    string(REPLACE "-" "_" name "${fault}")
    tlc_test(tlc_login_switch_trace_faulty_${name}_rejected LoginSwitchTrace LoginSwitchTrace.cfg deadlock
             SIMPLEWALK login_switch_walk DATA LoginSwitchTraceData SEED 1 STEPS 600 FAULTY ${fault})
endforeach()

# The push of friend status (models/FriendPush.tla): changes held for each AI and given at the start of a turn, never
# inside one, coalesced over a window, a new AI at once; never a pip, never to the AI it is about, filtered by kind.
# Its reversed witnesses: a note given mid-turn, a pip told, a change told to its own AI, a note before its window, a
# kind held though turned off, an AI's flips between working and idle held one by one, a stopped AI or a broken session
# told as a turn ending.
tlc_test(tlc_friend_push_spec FriendPush FriendPush.cfg pass)
# The stop instance: 1.1 million states, 43 s on two workers of amd-3 (2026-12-11).
tlc_test(tlc_friend_push_stop_spec FriendPush FriendPushStop.cfg pass WORKERS 4 CAP 300)
tlc_test(tlc_friend_push_mid_turn_rejected FriendPush witnesses/WFriendPushMidTurn.cfg action PROPERTY NoMidTurn)
tlc_test(tlc_friend_push_pips_rejected FriendPush witnesses/WFriendPushPips.cfg action PROPERTY PipsQuiet)
tlc_test(tlc_friend_push_self_rejected FriendPush witnesses/WFriendPushSelf.cfg invariant PROPERTY NeverToSelf)
tlc_test(tlc_friend_push_early_rejected FriendPush witnesses/WFriendPushEarly.cfg action PROPERTY Coalesced)
tlc_test(tlc_friend_push_unfiltered_rejected FriendPush witnesses/WFriendPushUnfiltered.cfg invariant PROPERTY Filtered)
tlc_test(tlc_friend_push_piled_rejected FriendPush witnesses/WFriendPushPiled.cfg invariant PROPERTY OnePerFriend)
# The stopped state (2026-12-10): a stopped AI told as idle (its cut turn as a turn ending), a stop told as a turn
# ending, a broken session told as a turn ending.
tlc_test(tlc_friend_push_stop_idle_rejected FriendPush witnesses/WFriendPushStopIdle.cfg action PROPERTY StopNotTurnEnded)
tlc_test(tlc_friend_push_stop_turn_rejected FriendPush witnesses/WFriendPushStopTurn.cfg action PROPERTY StopNotTurnEnded)
tlc_test(tlc_friend_push_broke_turn_rejected FriendPush witnesses/WFriendPushBrokeTurn.cfg action
         PROPERTY BrokeNotTurnEnded)
# Bound to the code: walks of the real hub (friend_push_walk: persons' prompts that open turns or steer running ones,
# children, a new AI, kinds turned off, time, notes riding on a prompt and to the AIs a new AI wakes, through the one
# guard Hub::notesGivable), each a behaviour of the spec; a driver whose activity lags as a steer comes (a note into the
# running turn), one whose activity flickers as a child starts, a clock a window ahead when giving, a notify not
# kept, and a stop the hub never held (its stopped AI's turn told as a turn ending), rejected.
foreach(seed 1 2 3)
    tlc_test(tlc_friend_push_trace_seed_${seed} FriendPushTrace FriendPushTrace.cfg pass
             SIMPLEWALK friend_push_walk DATA FriendPushTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault mid-turn pips early unfiltered stop-unheld)
    string(REPLACE "-" "_" name "${fault}")
    tlc_test(tlc_friend_push_trace_faulty_${name}_rejected FriendPushTrace FriendPushTrace.cfg deadlock
             SIMPLEWALK friend_push_walk DATA FriendPushTraceData SEED 1 STEPS 600 FAULTY ${fault})
endforeach()

# The supervised service name is shared by an old server's draining group and its replacement.
tlc_test(tlc_managed_service_spec ManagedService ManagedService.cfg pass)
tlc_test(tlc_managed_service_overlap_rejected ManagedService witnesses/WManagedServiceOverlap.cfg invariant PROPERTY OneProcessGroup)
tlc_test(tlc_managed_service_early_rejected ManagedService witnesses/WManagedServiceEarly.cfg action PROPERTY OnlyWhenDue)
tlc_test(tlc_managed_service_lost_schedule_rejected ManagedService witnesses/WManagedServiceForget.cfg invariant PROPERTY OneRunPerInterval)
# A stranger's group under the lease marker's old number never wedges the service (audit SWAP-20).
tlc_test(tlc_managed_service_number_rejected ManagedService witnesses/WManagedServiceNumber.cfg liveness)
tlc_test(tlc_managed_service_trace ManagedServiceTrace ManagedServiceTrace.cfg pass SERVICETRACE)

# The code trace includes delayed replies, confirmation and loss. Planted host mistakes must fail Matches.
tlc_test(tlc_login_preparation_spec LoginPreparation LoginPreparation.cfg pass)
tlc_test(tlc_login_preparation_trace LoginPreparationTrace LoginPreparationTrace.cfg pass LOGINPREPTRACE)
foreach(fault ack receipt)
    tlc_test(tlc_login_preparation_${fault} LoginPreparationTrace LoginPreparationTrace.cfg invariant
             PROPERTY Matches LOGINPREPTRACE FAULTY ${fault})
endforeach()

# Attention marks (src/sync/attention.h, models/Attention.tla): the spec, its reversed witnesses (a window's local clear,
# an event that marks a viewed session, no report on a new link, seqs kept across a server run), the code's walks on
# several seeds checked against it, and the walks of the broken code rejected.
tlc_test(tlc_attention_spec Attention Attention.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_attention_notify Attention AttentionNotify.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_attention_local Attention witnesses/WAttentionLocal.cfg liveness)
tlc_test(tlc_attention_postviewed Attention witnesses/WAttentionPostViewed.cfg invariant PROPERTY ViewedNeverMarked)
tlc_test(tlc_attention_nomend Attention witnesses/WAttentionNoMend.cfg invariant PROPERTY Agreed)
tlc_test(tlc_attention_keepseen Attention witnesses/WAttentionKeepSeen.cfg invariant PROPERTY OwedIsNew)
foreach(seed 1 2 3 4 5)
    tlc_test(tlc_attention_trace_${seed} AttentionTrace AttentionTrace.cfg pass ATTENTIONWALK SEED ${seed} STEPS 600)
endforeach()
foreach(fault local nomend postviewed keepseen)
    tlc_test(tlc_attention_trace_faulty_${fault} AttentionTrace AttentionTrace.cfg invariant PROPERTY Matches
             ATTENTIONWALK SEED 1 STEPS 600 FAULTY ${fault})
endforeach()

tlc_test(tlc_enrollment_cancel_spec EnrollmentCancel EnrollmentCancel.cfg pass)
tlc_test(tlc_enrollment_cancel_trace EnrollmentCancelTrace EnrollmentCancelTrace.cfg pass ENROLLCANCELTRACE)
foreach(fault id owner drain)
    tlc_test(tlc_enrollment_cancel_${fault} EnrollmentCancelTrace EnrollmentCancelTrace.cfg invariant
             PROPERTY Matches ENROLLCANCELTRACE FAULTY ${fault})
endforeach()

if(NEXUS_SERVER_PARTS)
    tlc_test(tlc_session_goal_trace SessionGoalTrace SessionGoalTrace.cfg pass GOALTRACE)
    foreach(fault ignore_stop early pending trust drop)
        tlc_test(tlc_session_goal_${fault} SessionGoalTrace SessionGoalTrace.cfg invariant PROPERTY Matches GOALTRACE FAULTY ${fault})
    endforeach()
endif()
# The window's record of reply images (src/reply_images.h, models/ReplyImages.tla): the spec, its reversed witnesses
# (the bytes shown unchecked, the asks uncapped, an unreachable server asked for ever), the code's walks on three
# seeds checked against it, and the walks of the broken code rejected.
tlc_test(tlc_reply_images_spec ReplyImages ReplyImages.cfg pass)
tlc_test(tlc_reply_images_no_recheck ReplyImages witnesses/WReplyImagesNoRecheck.cfg invariant PROPERTY ShownOnlyAllowed)
tlc_test(tlc_reply_images_no_cap ReplyImages witnesses/WReplyImagesNoCap.cfg invariant PROPERTY InFlightBound)
tlc_test(tlc_reply_images_endless_retry ReplyImages witnesses/WReplyImagesEndlessRetry.cfg liveness)
foreach(seed 1 2 3)
    tlc_test(tlc_reply_images_trace_${seed} ReplyImagesTrace ReplyImagesTrace.cfg pass IMAGEWALK SEED ${seed} STEPS 1000)
endforeach()
foreach(fault recheck cap retry)
    tlc_test(tlc_reply_images_trace_faulty_${fault} ReplyImagesTrace ReplyImagesTrace.cfg invariant PROPERTY Matches
             IMAGEWALK SEED 1 STEPS 400 FAULTY ${fault})
endforeach()
# The image menu (src/image_copy.h, models/ImageMenu.tla; issue #1098): the spec, a copy reachable (non-vacuity), its
# reversed witnesses (a copy on the opening press, a press off the shown menu passed on to the transcript), the code's
# walks on three seeds checked against it, and the walks of the broken gesture rejected.
tlc_test(tlc_image_menu_spec ImageMenu ImageMenu.cfg pass)
tlc_test(tlc_image_menu_copies ImageMenu witnesses/WImageMenuCopies.cfg invariant PROPERTY NoCopy)
tlc_test(tlc_image_menu_open_copies ImageMenu witnesses/WImageMenuOpenCopies.cfg invariant PROPERTY OpenCopiesNothing)
tlc_test(tlc_image_menu_off_press_passes ImageMenu witnesses/WImageMenuOffPressPasses.cfg invariant
         PROPERTY PressWhileShownIsTaken)
foreach(seed 1 2 3)
    tlc_test(tlc_image_menu_trace_${seed} ImageMenuTrace ImageMenuTrace.cfg pass
             SIMPLEWALK image_menu_walk DATA ImageMenuTraceData SEED ${seed} STEPS 1000)
endforeach()
foreach(fault open-copies off-press-passes)
    string(REPLACE "-" "_" tag ${fault})
    tlc_test(tlc_image_menu_trace_faulty_${tag} ImageMenuTrace ImageMenuTrace.cfg invariant PROPERTY Matches
             SIMPLEWALK image_menu_walk DATA ImageMenuTraceData SEED 1 STEPS 400 FAULTY ${fault})
endforeach()
# The AI health check's readiness book (src/server/ai_readiness.h, models/AIReadiness.tla): the spec on one AI with every
# kind of problem and on two AIs sharing the book's generations, its reversed witnesses (a stale verdict taken, a
# change that leaves ready showing: both the ready shown while the home is unreadable; no rechecks, so a privacy grant
# is never seen; an AI added with every default that is not ready), the code's walks on three seeds checked against it,
# and the walk of the broken book that takes stale verdicts rejected.
tlc_test(tlc_ai_readiness_spec MCAIReadiness MCAIReadiness.cfg pass NODEADLOCK NIGHTLY)
tlc_test(tlc_ai_readiness_two MCAIReadiness MCAIReadinessTwo.cfg pass NODEADLOCK WORKERS 4 NIGHTLY)
# The process wall's reads, an allow-list (ProcessWall.tla; docs/policy.md "The process wall"): every walk from /, ~ and
# above the AI's directory stays on the list, and its reversed witnesses: the home directory granted, the 2026-11-30 wall
# (/System and /Library whole, reached through the data volume's firmlink) and the work root above the AI granted.
tlc_test(tlc_process_wall MCProcessWall MCProcessWall.cfg pass)
tlc_test(tlc_process_wall_witness_home MCProcessWall witnesses/WProcessWallHome.cfg invariant PROPERTY NoPrivateReached)
tlc_test(tlc_process_wall_witness_whole_system MCProcessWall witnesses/WProcessWallWholeSystem.cfg invariant PROPERTY NoPrivateReached)
tlc_test(tlc_process_wall_witness_above MCProcessWall witnesses/WProcessWallAbove.cfg invariant PROPERTY NoWalkAbove)
# An AI's configured directories (ConfiguredDirs.tla): granted only while each is its own real path, off the floor and
# inside no AI's writes (the one list: the server's and the registry's); checked by name (the old rule), by its real path
# alone, or against the registry's writers alone, a link swapped in is what is granted. And the directories an AI is
# granted to write (OwnRoots), on a wall that lets the AI move one and leave a link at its name: a start grants a root
# only as its own real path (own_roots); where the wall keeps each root at its name, the name is the directory
# whatever the layer (wall_holds); resolved and granted, the rule before, at the start or by a wall built while the AI
# runs, the link's target is what is granted (witness_start_resolves, witness_call_resolves). Another session of the
# same AI may run while a start is in progress: a start grants what its check found, never a second look at the name
# (witness_recheck: a running session moves a root between the start's check and its grant). Each AI's memory
# directory is on the server's list (witness_no_memory: left off it, a directory inside one passes and is swapped).
tlc_test(tlc_configured_dirs MCConfiguredDirs MCConfiguredDirs.cfg pass)
tlc_test(tlc_configured_dirs_own_roots MCConfiguredDirs MCConfiguredDirsOwnRoots.cfg pass)
tlc_test(tlc_configured_dirs_wall_holds MCConfiguredDirs MCConfiguredDirsWallHolds.cfg pass)
tlc_test(tlc_configured_dirs_witness_start_resolves MCConfiguredDirs witnesses/WConfiguredDirsStartResolves.cfg invariant PROPERTY GrantedIsItsName)
tlc_test(tlc_configured_dirs_witness_call_resolves MCConfiguredDirs witnesses/WConfiguredDirsCallResolves.cfg invariant PROPERTY GrantedIsItsName)
tlc_test(tlc_configured_dirs_witness_recheck MCConfiguredDirs witnesses/WConfiguredDirsRecheck.cfg invariant PROPERTY GrantedIsItsName)
tlc_test(tlc_configured_dirs_witness_by_name MCConfiguredDirs witnesses/WConfiguredDirsByName.cfg invariant PROPERTY GrantedIsItsName)
tlc_test(tlc_configured_dirs_witness_real_only MCConfiguredDirs witnesses/WConfiguredDirsRealOnly.cfg invariant PROPERTY GrantedIsItsName)
tlc_test(tlc_configured_dirs_witness_two_lists MCConfiguredDirs witnesses/WConfiguredDirsTwoLists.cfg invariant PROPERTY GrantedIsItsName)
tlc_test(tlc_configured_dirs_witness_no_memory MCConfiguredDirs witnesses/WConfiguredDirsNoMemory.cfg invariant PROPERTY GrantedIsItsName)
# A check that reaches the provider (Muse: a real session) runs once per event that could change its answer, never on
# the clock (ContactsOnEvents), and its reversed witness: every recheck reaches it, as the code before 2026-11-30.
tlc_test(tlc_ai_readiness_provider MCAIReadiness MCAIReadinessProvider.cfg pass NODEADLOCK NIGHTLY)
tlc_test(tlc_ai_readiness_witness_timed_session MCAIReadiness witnesses/WReadyTimedSession.cfg invariant
         PROPERTY ContactsOnEvents NODEADLOCK)
tlc_test(tlc_ai_readiness_witness_stale MCAIReadiness witnesses/WReadyStale.cfg invariant PROPERTY ReadyTruthful
         NODEADLOCK)
tlc_test(tlc_ai_readiness_witness_silent MCAIReadiness witnesses/WReadySilent.cfg invariant PROPERTY ReadyTruthful
         NODEADLOCK)
tlc_test(tlc_ai_readiness_witness_no_recheck MCAIReadiness witnesses/WReadyNoRecheck.cfg liveness NODEADLOCK)
tlc_test(tlc_ai_readiness_witness_broken_default MCAIReadiness witnesses/WReadyBrokenDefault.cfg invariant
         PROPERTY DefaultsWork NODEADLOCK)
foreach(seed 1 2 3)
    tlc_test(tlc_ai_readiness_trace_${seed} AIReadinessTrace AIReadinessTrace.cfg pass READYWALK SEED ${seed} STEPS 1500)
endforeach()
tlc_test(tlc_ai_readiness_trace_faulty_stale AIReadinessTrace AIReadinessTrace.cfg invariant PROPERTY Matches
         READYWALK SEED 1 STEPS 1500 FAULTY stale)
tlc_test(tlc_ai_readiness_trace_faulty_timed AIReadinessTrace AIReadinessTrace.cfg invariant PROPERTY Matches
         READYWALK SEED 1 STEPS 1500 FAULTY timed)
# The health check's looks off the server's loop (src/server/ai_health.h Looks, models/HealthLook.tla): the spec on two
# AIs whose looks may never come back, its reversed witnesses (a look waited for past its deadline, another started
# where one is held, one that comes back told to nobody), the code's walks, and the broken code's walks rejected.
tlc_test(tlc_health_look_spec HealthLook HealthLook.cfg pass NODEADLOCK)
tlc_test(tlc_health_look_witness_pile HealthLook witnesses/WHealthLookPile.cfg invariant PROPERTY OneLook NODEADLOCK)
tlc_test(tlc_health_look_witness_wait HealthLook witnesses/WHealthLookWait.cfg liveness NODEADLOCK)
tlc_test(tlc_health_look_witness_silent HealthLook witnesses/WHealthLookSilent.cfg action PROPERTY BackTold NODEADLOCK)
foreach(seed 1 2 3)
    tlc_test(tlc_health_look_trace_${seed} HealthLookTrace HealthLookTrace.cfg pass NODEADLOCK
             SIMPLEWALK health_look_walk DATA HealthLookTraceData SEED ${seed} STEPS 1500)
endforeach()
foreach(fault pile wait silent)
    tlc_test(tlc_health_look_trace_faulty_${fault} HealthLookTrace HealthLookTrace.cfg invariant PROPERTY Matches
             NODEADLOCK SIMPLEWALK health_look_walk DATA HealthLookTraceData SEED 1 STEPS 1500 FAULTY ${fault})
endforeach()

# The system hotkey's zoom and fade (src/toggle_motion.h, models/ToggleMotion.tla): the spec, its reversed witnesses
# (a show seen before nexus's frame, as AppKit's grew the panel in; a hide that ends with the window left on the screen,
# AppKit's afterimage; every show animating), the code's walks on three seeds, and the walk of a window left on the
# screen after its fade rejected.
tlc_test(tlc_toggle_motion_spec ToggleMotion ToggleMotion.cfg pass)
tlc_test(tlc_toggle_motion_witness_stale_frame WToggleStaleFrame witnesses/WToggleStaleFrame.cfg invariant
         PROPERTY VeiledIsDark)
tlc_test(tlc_toggle_motion_witness_afterimage WToggleAfterimage witnesses/WToggleAfterimage.cfg invariant
         PROPERTY StillIsWhole)
tlc_test(tlc_toggle_motion_witness_every_show_moves WToggleEveryShowMoves witnesses/WToggleEveryShowMoves.cfg action
         PROPERTY OnlyTheHotkeyVeilsToAnimate)
foreach(seed 1 2 3)
    tlc_test(tlc_toggle_motion_trace_${seed} ToggleMotionTrace ToggleMotionTrace.cfg pass SIMPLEWALK toggle_motion_walk
             DATA ToggleMotionTraceData SEED ${seed} STEPS 1500)
endforeach()
tlc_test(tlc_toggle_motion_trace_faulty_linger ToggleMotionTrace ToggleMotionTrace.cfg invariant PROPERTY TraceMatches
         SIMPLEWALK toggle_motion_walk DATA ToggleMotionTraceData SEED 1 STEPS 1500 FAULTY linger)

# When the window tries an installed client module (src/client_reload_attempts.h, models/ReloadRetry.tla): the spec,
# its reversed witness (an install marked seen before it is tried, so a failure is final), the code's walks on three
# seeds, and the walk of attempts that give up at the first failure rejected.
tlc_test(tlc_reload_retry_spec ReloadRetry ReloadRetry.cfg pass)
tlc_test(tlc_reload_retry_seen_first WReloadRetrySeenFirst witnesses/WReloadRetrySeenFirst.cfg invariant
         PROPERTY GivesUpOnlyAtMax)
foreach(seed 1 2 3)
    tlc_test(tlc_reload_retry_trace_${seed} ReloadRetryTrace ReloadRetryTrace.cfg pass SIMPLEWALK reload_walk
             DATA ReloadRetryTraceData SEED ${seed} STEPS 600)
endforeach()
tlc_test(tlc_reload_retry_trace_faulty_seen ReloadRetryTrace ReloadRetryTrace.cfg invariant PROPERTY TraceMatches
         SIMPLEWALK reload_walk DATA ReloadRetryTraceData SEED 1 STEPS 400 FAULTY seen)

# The find bar's cursor over a growing transcript (src/transcript_find.h, models/FindCursor.tla): the spec, its reversed
# witness (a cursor kept as its place in the list, which history arriving moves), the code's walks on three seeds, and
# the walk of the finder that keeps its place rejected.
# The Windows notification's bookkeeping (src/notice_tray.h, models/NoticeTray.tla): the spec, its two reversed
# witnesses (a withdrawal that leaves the balloon up, one that leaves the icon), the code's walks on three seeds, and the
# two faulty trays' walks rejected.
tlc_test(tlc_notice_tray_spec NoticeTray NoticeTray.cfg pass)
tlc_test(tlc_notice_tray_stale NoticeTray witnesses/WNoticeTrayStale.cfg invariant PROPERTY BalloonOutstanding)
tlc_test(tlc_notice_tray_keepicon NoticeTray witnesses/WNoticeTrayKeepIcon.cfg invariant PROPERTY IconWhileOutstanding)
foreach(seed 1 2 3)
    tlc_test(tlc_notice_tray_trace_${seed} NoticeTrayTrace NoticeTrayTrace.cfg pass SIMPLEWALK notice_tray_walk
             DATA NoticeTrayTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault stale keepicon)
    tlc_test(tlc_notice_tray_trace_faulty_${fault} NoticeTrayTrace NoticeTrayTrace.cfg invariant PROPERTY TraceMatches
             SIMPLEWALK notice_tray_walk DATA NoticeTrayTraceData SEED 1 STEPS 400 FAULTY ${fault})
endforeach()

# The prompt's history (src/prompt_history.h, models/PromptHistory.tla): the spec, its four reversed witnesses (a recall
# over a draft, Up past the oldest, a browse kept through an edit, the oldest wrapping to the newest), the code's walks
# on three seeds, and the walk of the host that tells the history a draft is empty rejected.
tlc_test(tlc_prompt_history_spec PromptHistory PromptHistory.cfg pass)
tlc_test(tlc_prompt_history_overwrite PromptHistory witnesses/WPromptHistoryOverwrite.cfg action PROPERTY NeverOverDraft)
tlc_test(tlc_prompt_history_range PromptHistory witnesses/WPromptHistoryRange.cfg invariant PROPERTY InRange)
tlc_test(tlc_prompt_history_edit PromptHistory witnesses/WPromptHistoryEdit.cfg invariant PROPERTY EditEnds)
tlc_test(tlc_prompt_history_wrap PromptHistory witnesses/WPromptHistoryWrap.cfg action PROPERTY NoWrap)
foreach(seed 1 2 3)
    tlc_test(tlc_prompt_history_trace_${seed} PromptHistoryTrace PromptHistoryTrace.cfg pass SIMPLEWALK prompt_history_walk
             DATA PromptHistoryTraceData SEED ${seed} STEPS 600)
endforeach()
tlc_test(tlc_prompt_history_trace_faulty_overwrite PromptHistoryTrace PromptHistoryTrace.cfg invariant PROPERTY TraceMatches
         SIMPLEWALK prompt_history_walk DATA PromptHistoryTraceData SEED 1 STEPS 400 FAULTY overwrite)

tlc_test(tlc_find_cursor_spec FindCursor FindCursor.cfg pass WORKERS 4)
tlc_test(tlc_find_cursor_ordinal FindCursor witnesses/WFindOrdinal.cfg action PROPERTY Stable)
foreach(seed 1 2 3)
    tlc_test(tlc_find_cursor_trace_${seed} FindCursorTrace FindCursorTrace.cfg pass SIMPLEWALK find_walk DATA FindCursorTraceData SEED ${seed} STEPS 600)
endforeach()
tlc_test(tlc_find_cursor_trace_faulty_ordinal FindCursorTrace FindCursorTrace.cfg invariant PROPERTY TraceMatches
         SIMPLEWALK find_walk DATA FindCursorTraceData SEED 1 STEPS 400 FAULTY ordinal)

# The config helper's store (tools/config/local.go, models/ConfigJournal.tla): state.json and its append-only history
# journal, committed in two files with a crash at any step. The spec on its small instance; each reversed witness
# rejected (state.json committed before the journal holds the entry, a reader past the committed length, a write that
# does not truncate first); and the code's walks (journalWalk, run by `go test`) checked against the spec over seeds.
tlc_test(tlc_config_journal_spec ConfigJournal ConfigJournal.cfg pass)
tlc_test(tlc_config_journal_witness_state_first WCJStateFirst witnesses/WCJStateFirst.cfg invariant
         PROPERTY HistoryExact)
tlc_test(tlc_config_journal_witness_read_past WCJReadPast witnesses/WCJReadPast.cfg invariant PROPERTY ReadAll)
tlc_test(tlc_config_journal_witness_no_truncate WCJNoTruncate witnesses/WCJNoTruncate.cfg invariant
         PROPERTY HistoryExact)
foreach(seed 1 2 3)
    tlc_test(tlc_config_journal_trace_seed_${seed} ConfigJournalTrace ConfigJournalTrace.cfg pass SEED ${seed}
             STEPS 300 CONFIGWALK)
endforeach()

# One home (models/OneHome.tla, docs/one-home.md): an AI's memory is one directory on every account and across every
# restart, a driver never reads an old home the server no longer grants, and a turn whose grant is taken away goes
# on; its reversed witnesses, a grant taken away that leaves the driver reading it, a memory per account, and a turn
# ended for good by a grant taken away.
tlc_test(tlc_one_home_spec OneHome OneHome.cfg pass)
tlc_test(tlc_one_home_keep_read_rejected OneHome witnesses/WOneHomeKeepRead.cfg invariant PROPERTY NeverWider)
tlc_test(tlc_one_home_memory_per_account_rejected OneHome witnesses/WOneHomeMemoryPerAccount.cfg invariant
         PROPERTY MemorySame)
# A grant taken away mid-turn that ends the turn for good, as before the server's stop was resumed (Supervisor::
# stopWeaker): rejected by TurnEndsOnlyAtFinish.
tlc_test(tlc_one_home_stop_ends_rejected OneHome witnesses/WOneHomeStopEnds.cfg action PROPERTY TurnEndsOnlyAtFinish)
# Bound to the code: the Supervisor's walks (one_home_walk: prompts, turns, account switches, restarts, old homes
# dropped, added and let go of, syncs), each a behaviour of the spec; a sync that leaves the driver, and a memory per
# account, rejected.
if(NEXUS_SERVER_PARTS)
    add_executable(one_home_walk one_home_walk.cpp)
    target_link_libraries(one_home_walk PRIVATE nexus_supervisor)
    target_compile_options(one_home_walk PRIVATE ${warnings})
    add_dependencies(model_checks one_home_walk)
endif()
foreach(seed 1 2 3)
    tlc_test(tlc_one_home_trace_seed_${seed} OneHomeTrace OneHomeTrace.cfg pass
             SIMPLEWALK one_home_walk DATA OneHomeTraceData SEED ${seed} STEPS 400)
endforeach()
foreach(fault keep-read memory)
    string(REPLACE "-" "_" name "${fault}")
    tlc_test(tlc_one_home_trace_faulty_${name}_rejected OneHomeTrace OneHomeTrace.cfg deadlock
             SIMPLEWALK one_home_walk DATA OneHomeTraceData SEED 1 STEPS 400 FAULTY ${fault})
endforeach()
# nexus keeps house (src/server/housekeeping.h, models/Housekeeping.tla): the spec with whole clones on and with clones
# listed only (the default), its reversed witnesses (a listed directory removed without judging it again, so one in use
# goes; a clone's unpushed work removed; a directory outside the managed roots removed; a dry run that removes; a low
# disk never answered; a run left going behind its stopped server; a test harness's server running on the timer), the
# code's walks on three seeds checked against it (the server stopping and starting again, under a harness or not), and
# the walks over an Fs that lies to the code as broken code would see the world rejected.
if(NEXUS_SERVER_PARTS)
    add_executable(housekeeping_walk housekeeping_walk.cpp)
    target_link_libraries(housekeeping_walk PRIVATE nexus_housekeeping)
    target_compile_options(housekeeping_walk PRIVATE ${warnings})
    add_dependencies(model_checks housekeeping_walk)
    tlc_test(tlc_housekeeping_spec MCHousekeeping Housekeeping.cfg pass WORKERS 4)
    tlc_test(tlc_housekeeping_list_only MCHousekeeping HousekeepingListOnly.cfg pass WORKERS 4)
    tlc_test(tlc_housekeeping_no_recheck WHouseNoRecheck witnesses/WHouseNoRecheck.cfg action PROPERTY RemovesOnlySafe)
    tlc_test(tlc_housekeeping_unpushed WHouseUnpushed witnesses/WHouseUnpushed.cfg action PROPERTY RemovesOnlySafe)
    tlc_test(tlc_housekeeping_outside WHouseOutside witnesses/WHouseOutside.cfg invariant PROPERTY NothingOutside)
    tlc_test(tlc_housekeeping_dry_removes WHouseDryRemoves witnesses/WHouseDryRemoves.cfg action
             PROPERTY DryRemovesNothing)
    tlc_test(tlc_housekeeping_pressure_ignored WHousePressureIgnored witnesses/WHousePressureIgnored.cfg liveness)
    tlc_test(tlc_housekeeping_run_outlives_server WHouseRunOutlivesServer witnesses/WHouseRunOutlivesServer.cfg invariant
             PROPERTY NoRunWithoutServer)
    tlc_test(tlc_housekeeping_harness_runs WHouseHarnessRuns witnesses/WHouseHarnessRuns.cfg invariant
             PROPERTY UnscheduledAsksOnly)
    foreach(seed 1 2 3)
        tlc_test(tlc_housekeeping_trace_${seed} HousekeepingTrace HousekeepingTrace.cfg pass SIMPLEWALK housekeeping_walk
                 DATA HousekeepingTraceData SEED ${seed} STEPS 1500)
    endforeach()
    foreach(fault recheck dirty outside)
        tlc_test(tlc_housekeeping_trace_faulty_${fault} HousekeepingTrace HousekeepingTrace.cfg invariant
                 PROPERTY TraceMatches SIMPLEWALK housekeeping_walk DATA HousekeepingTraceData SEED 1 STEPS 1500
                 FAULTY ${fault})
    endforeach()
    # A server that ignores NEXUS_HOUSEKEEPING=off starts a timer or pressure run the spec has no step for.
    tlc_test(tlc_housekeeping_trace_faulty_unscheduled HousekeepingTrace HousekeepingTrace.cfg deadlock
             SIMPLEWALK housekeeping_walk DATA HousekeepingTraceData SEED 1 STEPS 1500 FAULTY unscheduled)
    add_executable(terminal_pointer_walk terminal_pointer_walk.cpp)
    target_include_directories(terminal_pointer_walk PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_options(terminal_pointer_walk PRIVATE ${warnings})
    add_dependencies(model_checks terminal_pointer_walk)
    tlc_test(tlc_terminals_pointer_spec TerminalPointer TerminalPointer.cfg pass)
    tlc_test(tlc_terminals_pointer_orphan TerminalPointerTrace TerminalPointerTrace.cfg invariant
             PROPERTY TraceMatches SIMPLEWALK terminal_pointer_walk DATA TerminalPointerTraceData SEED 1
             STEPS 200 FAULTY orphan)
    tlc_test(tlc_terminals_pointer_trace TerminalPointerTrace TerminalPointerTrace.cfg pass
             SIMPLEWALK terminal_pointer_walk DATA TerminalPointerTraceData SEED 1 STEPS 200)
    tlc_test(tlc_terminals_pointer_faulty TerminalPointerTrace TerminalPointerTrace.cfg invariant
             PROPERTY TraceMatches SIMPLEWALK terminal_pointer_walk DATA TerminalPointerTraceData SEED 1
             STEPS 200 FAULTY shift)

    # The server terminals' walk (src/server/terminal_book.h, sync::Applier, sync::terminalFate), for
    # ServerTerminalsTrace.tla.
    add_executable(terminals_walk terminals_walk.cpp)
    target_link_libraries(terminals_walk PRIVATE nexus_terminal_book)
    target_compile_options(terminals_walk PRIVATE ${warnings})
    add_dependencies(model_checks terminals_walk)

    # The server's terminals (docs/terminals.md, ServerTerminals.tla): the bounded state space with liveness, a reversed
    # witness per property, code traces of TerminalBook, sync::Applier and sync::terminalFate, and faulty traces
    # rejected.
    tlc_test(tlc_terminals_spec ServerTerminals ServerTerminals.cfg pass WORKERS 4 CAP 300)
    tlc_test(tlc_terminals_witness_replay WTermReplay witnesses/WTermReplay.cfg invariant PROPERTY InputOnceInOrder)
    tlc_test(tlc_terminals_witness_any_epoch WTermAnyEpoch witnesses/WTermAnyEpoch.cfg invariant
             PROPERTY InputOnlyToItsRun)
    tlc_test(tlc_terminals_witness_input_after_end WTermInputAfterEnd witnesses/WTermInputAfterEnd.cfg action
             PROPERTY NoInputUnlessRunning)
    tlc_test(tlc_terminals_witness_detach_kills WTermDetachKills witnesses/WTermDetachKills.cfg action
             PROPERTY DetachKeepsRunning)
    tlc_test(tlc_terminals_witness_restart_silent WTermRestartSilent witnesses/WTermRestartSilent.cfg action
             PROPERTY RestartShown)
    tlc_test(tlc_terminals_witness_exit_hidden WTermExitHidden witnesses/WTermExitHidden.cfg liveness)
    tlc_test(tlc_terminals_witness_restart_kept WTermRestartKept witnesses/WTermRestartKept.cfg liveness)
    tlc_test(tlc_terminals_witness_apply_stalls WTermApplyStalls witnesses/WTermApplyStalls.cfg liveness)
    foreach(seed 1 2 3)
        tlc_test(tlc_terminals_trace_seed_${seed} ServerTerminalsTrace ServerTerminalsTrace.cfg pass
                 SIMPLEWALK terminals_walk DATA ServerTerminalsTraceData SEED ${seed} STEPS 600)
    endforeach()
    foreach(fault replay fate epoch)
        tlc_test(tlc_terminals_trace_faulty_${fault}_rejected ServerTerminalsTrace ServerTerminalsTrace.cfg invariant
                 PROPERTY TraceMatches SIMPLEWALK terminals_walk DATA ServerTerminalsTraceData SEED 1 STEPS 600
                 FAULTY ${fault})
    endforeach()
endif()
