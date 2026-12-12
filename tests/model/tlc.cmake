# Runs one TLC check and judges its outcome. Invoked by ctest as `cmake -D... -P tlc.cmake`.
#
#   WORK        a directory of its own for this run (emptied first); TLC runs there on a copy of the module it
#               checks, so the checkout never gains the files TLC writes beside a spec
#   MODELS      the models/ directory of the checkout (MODULE and CFG are copied; TLC reads the rest in place)
#   MODULE      the module TLC checks (e.g. MCWindow)
#   CFG         the configuration file, relative to MODELS (e.g. MCWindow.cfg or witnesses/WSendToActive.cfg)
#   EXPECT      pass | invariant | action | liveness | deadlock
#   PROPERTY    with invariant or action: the property whose violation is expected (TLC does not name the temporal
#               property it found violated, so with liveness the cfg names the one temporal property it checks)
#   WALK        optional: the walk program (trace_walk, or label_walk); it is run first and writes DATA.tla into WORK
#   DATA        with WALK: the module the walk writes, WindowTraceData unless given
#   SEED, STEPS, AIS   with WALK: the walk's seed, step count and number of AIs (label_walk: of remotes)
#   FAULTY      with WALK: send walks the test-only model with a faulty send, queue the one with a faulty queue,
#               move the one whose move_tab leaves active behind, queue-cap the one whose queue drops its oldest past
#               four, send-trim the one whose send strips trailing spaces, send-dedup the one whose send of the
#               text just sent appends nothing, close the one whose close_tab removes an AI, board-move the one
#               whose move_tab puts a dashboard among the AIs, board-close the one whose close_tab removes a
#               dashboard, close-fallback the one whose close of the active tab ignores the selection history,
#               remove-ai (with CHURN) the one whose remove_ai leaves the tab's id in the history, add-board (with
#               BOARDCHURN) the one whose add_dashboard puts the tab at the AIs' end, remove-board (with BOARDCHURN)
#               the one whose remove_dashboard leaves the tab's id in the history;
#               for label_walk, before the one that takes the label to return to at a session's first observation
#   BOARDS      with WALK: the constructor's dashboard list trace_walk makes the model with (--boards, 0 to 3; 1 unless
#               given)
#   CHURN       with WALK: ON walks the AIs coming and going (trace_walk --ais-churn)
#   BOARDCHURN  with WALK: ON walks the dashboards coming and going (trace_walk --boards-churn)
#   LINKWALK    optional, in place of WALK: tests/sync's link_walk program; it is run first and writes
#               LinkTraceData.tla into WORK, with SEED, STEPS and WINDOWS (its windows), and FAULTY one of applier,
#               mirror, tail, close or ensure
#   STRIPWALK   optional, in place of WALK: strip_walk; it is run first and writes AIStripTraceData.tla into WORK,
#               with SEED, STEPS and AIS (2 or 3), and FAULTY one of forget, wait
#   GLIDEWALK   optional, in place of WALK: glide_walk; it is run first and writes GlideTraceData.tla into WORK, with
#               SEED and STEPS, and FAULTY keyup for the scroller that loses an arrow's release, or pan-end for the
#               one that leaves a finger's band standing past an end
#   PANWALK     optional, in place of WALK: touch_pan_walk; it is run first and writes TouchPanTraceData.tla into WORK,
#               with SEED and STEPS, and FAULTY cancel for the pan that forgets its finger's cancel, or caught for the
#               one that passes on the lift of the finger that stopped a coast
#   LOGINPREPWALK optional: login_preparation_trace, writes LoginPreparationTraceData.tla; FAULTY ack or browser
#   MENUWALK    optional, in place of WALK: account_menu_walk; it is run first and writes AccountMenuTraceData.tla
#               into WORK, with SEED and STEPS, and FAULTY sideways for the gesture that keeps the menu on a sideways move
#   SESSIONMENUWALK optional, in place of WALK: session_menu_walk; it is run first and writes SessionMenuTraceData.tla
#               into WORK, with SEED and STEPS, and FAULTY sideways for the gesture that keeps the menu on a sideways move
#               or click for the one whose click on the tab never leaves the menu open, or command for the host that
#               shows the session Command-Up/Down lights at once, or follow for the gesture whose following ends when
#               a Command tab key lands on a tab that is not an AI's, or pass for the menu that lets every window binding
#               through
#   SUPWALK     optional, in place of WALK: tests/server's supervisor_walk; it is run first and writes
#               SupervisorTraceData.tla into WORK, with SEED and STEPS, FAULTY one of turn, resume, queue,
#               limit, setting, account, activity, dir, interrupt, recover, switch, remove or unknown (both with CHURN), or
#               continue (with REPORTS), CHURN ON for the AI taken out of ais.json and put back (supervisor_walk
#               --ais-churn), REPORTS ON for the driver's reports of child agents, busy and limits (--reports),
#               SWAPS ON for swaps that adopt the driver alive and the stale driver's retirement (--swaps), and
#               COMPACTIONS ON for the harness's compactions (--compactions)
#   DRIVERWALK  optional, in place of WALK: the Claude driver's walk (drivers/claude/dist/test/walk.js), run under
#               NODE; it is run first and writes ClaudeDriverTraceData.tla into WORK, with SEED and STEPS, and FAULTY
#               one of settings, refusal, latch, secret, bus
#   DRIVERTESTS optional, in place of WALK: the Claude driver's unit tests (drivers/claude/dist/test/unit/
#               driver.test.js), run under NODE with NEXUS_DRIVER_TRACE set; they write ClaudeDriverTraceData.tla
#               into WORK, the traces of every test that keeps to the model
#   AGENTSWALK  optional, in place of WALK: the Claude driver's child-agent walk (drivers/claude/dist/test/
#               agents-walk.js), run under NODE; it is run first and writes ClaudeChildAgentsTraceData.tla into WORK,
#               with SEED and STEPS, and FAULTY one of all-tasks, any-run, no-clear, no-busy, no-shells
#   NODEWALK    optional, in place of WALK: another walk of the Claude driver's (drivers/claude/dist/test/<name>.js),
#               run under NODE as `<walk> SEED STEPS [--faulty-FAULTY] WORK/DATA.tla`
#   NODE        with DRIVERWALK, DRIVERTESTS, AGENTSWALK or NODEWALK: node (Node 20.19 or newer)
#   PYWALK      optional, in place of WALK: a walk of the rpc driver (drivers/rpc/wake_walk.py, turn_walk.py or
#               child_agents_walk.py), run under PYTHON (3.11 or newer) from its own directory; it writes DATA.tla
#               (RpcWakeTraceData unless given) into WORK, with SEED, STEPS and FAULTY (wake_walk.py: running-only,
#               reap, no-busy; turn_walk.py: ends-unanswered, interrupt-kills, tool-survives; child_agents_walk.py:
#               zero-on-success, blind)
#   SECWALK     optional, in place of WALK: tests/sync's secrets_walk; it is run first and writes
#               SecretsTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of store-late, echo, driver, driver-echo,
#               retire-silent
#   SIGNWALK    optional, in place of WALK: tests/sync's signin_walk; it is run first and writes
#               SignInTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of claim, callback, stray
#   PASTEWALK   optional, in place of WALK: tests/sync's signin_paste_walk; it is run first and writes
#               SignInPasteTraceData.tla into WORK, with SEED and STEPS, and FAULTY code
#   ACCWALK     optional, in place of WALK: tests/accounts' accounts_walk; it is run first and writes
#               AccountsTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of stay, harness, instance, limit
#   RECONNECTWALK optional, in place of WALK: tests/sync's reconnect_walk; it is run first and writes
#               ReconnectTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of cached, no-reset
#   RELAYWALK   optional, in place of WALK: tests/relay's relay_walk; it is run first and writes
#               RelayLifeTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of resend, early-end, ack-delivered
#   OVERLAYWALK optional, in place of WALK: tests/model's overlay_walk program; it is run first and writes
#               OverlayTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of hide-unkeyed, hotkey-hides,
#               strand, switch-kept
#   LOCKWALK    optional, in place of WALK: tests/model's lock_walk program; it is run first and writes
#               ClientLockTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of stale, draw, idle
#   TSWALK      optional, in place of WALK: the Tailscale shim's lifecycle module (src/tailscale/lifecycle), whose walk
#               (./walk) runs under GO, offline, with the local toolchain (the module needs no other); it is run
#               first and writes TailscaleTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of ready, url,
#               close, table, down, stale, sticky
#   GO          with TSWALK or SPRINTWALK: a go command, 1.21 or newer (SPRINTWALK: 1.23); with CONFIGWALK, the one
#               tools/config builds with
#   SPRINTWALK  optional, in place of WALK: tools/sprint, whose walk (walk_test.go TestTraceWalk) runs under GO, offline;
#               it is run first and writes SprintHookTraceData.tla into WORK, with SEED and STEPS, and FAULTY autohook
#               for the helper before 2026-12-01, which hooked the AI in on its own, or norehook for the server
#               before 2026-12-01, which lost the AI's own hook with every new bus hook
#   CONFIGWALK  optional, in place of WALK: the config helper's module (tools/config), whose store walk (journalWalk,
#               local_walk_test.go: TestJournalWalk) runs under GO as a test, offline, with the local toolchain; it is
#               run first and writes ConfigJournalTraceData.tla into WORK, with SEED and STEPS
#   READYWALK   optional, in place of WALK: tests/model's readiness_walk; it is run first and writes
#               AIReadinessTraceData.tla into WORK, with SEED and STEPS, and FAULTY stale for the book that takes a
#               verdict whatever generation its check started at, or timed for the book whose every recheck reaches
#               the provider
#   ATTACHWALK  optional, in place of WALK: tests/model's attachments_walk; it is run first and writes
#               PromptAttachmentsTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of sends-loading, drops,
#               locked
#   ATTENTIONWALK optional, in place of WALK: tests/model's attention_trace; it is run first and writes
#               AttentionTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of local, nomend, postviewed,
#               keepseen
#   IMAGEWALK   optional, in place of WALK: tests/model's reply_images_walk; it is run first and writes
#               ReplyImagesTraceData.tla into WORK, with SEED and STEPS, and FAULTY one of recheck, cap, retry
#   SIMPLEWALK  optional, in place of WALK: a walk run as `<walk> SEED STEPS WORK/DATA.tla [--faulty-FAULTY]`
#   NOCHECK_DEADLOCK  optional: ON passes -deadlock (TLC then does not report deadlock)
#   WORKERS     optional: TLC's worker count (-workers), 2 unless given
#   CAP         optional: the cap on the TLC run in seconds, 60 unless given; 0 for none (NEXUS_TLC_UNCAPPED)
#   SPLIT       optional: rest:<name>, every property of the cfg but one, or as:<name>=<part>, a part of it alone (below)
#   TEMPORALCFG optional: append this cfg fragment, relative to MODELS, to an as:<name>=<part> check
#
# The TLC jar is $ENV{TLA2TOOLS_JAR}; java is $ENV{JAVA}, else `java` on PATH. Each TLC run is capped at CAP seconds,
# unless CAP is 0.

cmake_minimum_required(VERSION 3.28)

foreach(v WORK MODELS MODULE CFG EXPECT)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: ${v} is not set")
    endif()
endforeach()

if("$ENV{TLA2TOOLS_JAR}" STREQUAL "")
    message(FATAL_ERROR
        "TLA2TOOLS_JAR is not set. Set it to the path of tla2tools.jar (the TLA+ tools, github.com/tlaplus/tlaplus "
        "releases), for example: export TLA2TOOLS_JAR=/path/to/tla2tools.jar. The model tests cannot run without it.")
endif()
set(jar "$ENV{TLA2TOOLS_JAR}")
if(NOT EXISTS "${jar}")
    message(FATAL_ERROR "TLA2TOOLS_JAR is ${jar}, which does not exist. Set it to the path of tla2tools.jar.")
endif()

if(NOT "$ENV{JAVA}" STREQUAL "")
    set(java "$ENV{JAVA}")
else()
    find_program(java java)
    if(NOT java)
        message(FATAL_ERROR "No java on PATH. Put a Java 11 or newer on PATH, or set JAVA to its path.")
    endif()
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/tmp")
# WORK holds the module TLC checks and its cfg, copied there, and what a walk writes; every other module the check
# EXTENDS or INSTANCEs TLC reads in place from MODELS/witnesses, then MODELS (its TLA-Library path, below), as it found
# them in the copy of all of them this made before: a witness's module first, where both had one name. TLC writes only
# beside the module it checks and under -metadir, both in WORK, so the checkout still gains nothing. Copying all of
# models/ (1,500 files, 8 MB) cost every check about 0.11 s of its 0.9 (hetzner2, 2026-12-04).
foreach(dir "${MODELS}/witnesses" "${MODELS}")
    if(EXISTS "${dir}/${MODULE}.tla")
        file(COPY "${dir}/${MODULE}.tla" DESTINATION "${WORK}")
        break()
    endif()
endforeach()
if(EXISTS "${MODELS}/${CFG}")
    file(COPY "${MODELS}/${CFG}" DESTINATION "${WORK}")
endif()
if(CMAKE_HOST_WIN32)
    set(tla_library "${MODELS}/witnesses;${MODELS}")
else()
    set(tla_library "${MODELS}/witnesses:${MODELS}")
endif()
get_filename_component(cfg_name "${CFG}" NAME)

# SPLIT rest:<name>: check the instance with every property of its cfg but <name>. SPLIT as:<name>=<part>: check it with
# <part> in place of <name> and no other property. Every invariant either way. tlc_test's SPLIT declares the rest and
# one test per part, and the spec defines the parts so that their conjunction is the property (Supervisor.tla,
# SettlesOdd and SettlesEven), so between them the tests check every property of the cfg. A temporal part may supply
# a TEMPORALCFG that omits state unobserved by the property and the fair transition relation. A large instance's
# time is in its temporal property, not its states or action properties (MCSupervisorSwitch.cfg on four cores of a
# loaded 16-thread host, 2026-11-15: invariants and its 20 action properties 7.8 s, the temporal property Settles alone
# 67.9 s, all of them 122 s), and in each part less than half of it (one prompt's Settles 38.7 s, both 94.2 s),
# so the parts run side by side in CI shards of their own.
if(DEFINED SPLIT AND NOT "${SPLIT}" STREQUAL "")
    set(split_part "")
    if(SPLIT MATCHES "^rest:([A-Za-z_][A-Za-z0-9_]*)$")
        set(split_mode rest)
        set(split_names ${CMAKE_MATCH_1})
    elseif(SPLIT MATCHES "^as:([A-Za-z_][A-Za-z0-9_]*)=([A-Za-z_][A-Za-z0-9_]*)$")
        set(split_mode only)
        set(split_names ${CMAKE_MATCH_1})
        set(split_part ${CMAKE_MATCH_2})
    else()
        message(FATAL_ERROR "tlc.cmake: SPLIT is ${SPLIT}, not rest:<name> or as:<name>=<part>")
    endif()
    file(STRINGS "${WORK}/${cfg_name}" cfg_lines)
    set(in_properties FALSE)
    set(seen "")
    set(kept "")
    set(cfg_out "")
    foreach(line IN LISTS cfg_lines)
        if(line MATCHES "^[A-Z]")
            if(line MATCHES "^PROPERT(Y|IES)[ \t]*$")
                set(in_properties TRUE)
            elseif(line MATCHES "^PROPERT")
                message(FATAL_ERROR "tlc.cmake: SPLIT needs ${cfg_name}'s properties one to a line under PROPERTIES")
            else()
                set(in_properties FALSE)
            endif()
            string(APPEND cfg_out "${line}\n")
        elseif(in_properties AND line MATCHES "^[ \t]+([A-Za-z_][A-Za-z0-9_]*)[ \t]*$")
            set(property ${CMAKE_MATCH_1})
            list(FIND split_names ${property} at)
            if(NOT at EQUAL -1)
                list(APPEND seen ${property})
            endif()
            if(split_mode STREQUAL "only" AND NOT at EQUAL -1)
                string(APPEND cfg_out "    ${split_part}\n")
                list(APPEND kept "${split_part} (in place of ${property})")
            elseif(split_mode STREQUAL "rest" AND at EQUAL -1)
                string(APPEND cfg_out "${line}\n")
                list(APPEND kept ${property})
            endif()
        elseif(in_properties AND line MATCHES "^[ \t]+[^ \t\\\\]")
            message(FATAL_ERROR "tlc.cmake: SPLIT needs ${cfg_name}'s properties one to a line; this one is not: ${line}")
        else()
            string(APPEND cfg_out "${line}\n")
        endif()
    endforeach()
    foreach(name IN LISTS split_names)
        list(FIND seen ${name} at)
        if(at EQUAL -1)
            message(FATAL_ERROR "tlc.cmake: SPLIT names ${name}, which is not among ${cfg_name}'s PROPERTIES")
        endif()
    endforeach()
    if(kept STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: SPLIT ${SPLIT} leaves ${cfg_name} with no property to check")
    endif()
    string(REPLACE ";" " " kept_text "${kept}")
    message("${cfg_name}, SPLIT ${SPLIT}: every invariant, and properties ${kept_text}")
    set(cfg_name "${split_mode}${split_part}-${cfg_name}")
    if(DEFINED TEMPORALCFG AND NOT "${TEMPORALCFG}" STREQUAL "")
        if(NOT split_mode STREQUAL "only")
            message(FATAL_ERROR "TEMPORALCFG is only valid on temporal-property shards")
        endif()
        file(READ "${MODELS}/${TEMPORALCFG}" extra)
        string(APPEND cfg_out "\n${extra}\n")
    endif()
    file(WRITE "${WORK}/${cfg_name}" "${cfg_out}")
endif()

if((DEFINED DRIVERWALK AND NOT "${DRIVERWALK}" STREQUAL "") OR (DEFINED DRIVERTESTS AND NOT "${DRIVERTESTS}" STREQUAL ""))
    if(NOT DEFINED NODE OR "${NODE}" STREQUAL "" OR NODE MATCHES "NOTFOUND$")
        message(FATAL_ERROR "No node on PATH when this build was configured. The Claude driver's trace checks run its "
            "walk and unit tests under Node: put Node 20.19 or newer on PATH (the fleet's sdk/bin) and configure again.")
    endif()
    set(program "${DRIVERWALK}${DRIVERTESTS}")
    if(NOT EXISTS "${program}")
        message(FATAL_ERROR "${program} does not exist: build the Claude driver first, with `npm ci && npm run build` "
            "in drivers/claude.")
    endif()
    if(DEFINED DRIVERWALK AND NOT "${DRIVERWALK}" STREQUAL "")
        set(walk_args "${DRIVERWALK}" "${SEED}" "${STEPS}")
        if(FAULTY STREQUAL "settings" OR FAULTY STREQUAL "refusal" OR FAULTY STREQUAL "latch" OR FAULTY STREQUAL "secret"
                OR FAULTY STREQUAL "bus")
            list(APPEND walk_args "--faulty-${FAULTY}")
        elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
            message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not settings, refusal, latch, secret or bus")
        endif()
        execute_process(COMMAND "${NODE}" ${walk_args} "${WORK}/ClaudeDriverTraceData.tla"
            RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    else()
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env "NEXUS_DRIVER_TRACE=${WORK}/ClaudeDriverTraceData.tla"
                "${NODE}" --test "${DRIVERTESTS}"
            WORKING_DIRECTORY "${WORK}"
            RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    endif()
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "the Claude driver's ${program} failed (${walk_rc}): ${walk_out}")
    endif()
    if(NOT EXISTS "${WORK}/ClaudeDriverTraceData.tla")
        message(FATAL_ERROR "${program} wrote no ClaudeDriverTraceData.tla into ${WORK}")
    endif()
elseif(DEFINED AGENTSWALK AND NOT "${AGENTSWALK}" STREQUAL "")
    if(NOT DEFINED NODE OR "${NODE}" STREQUAL "" OR NODE MATCHES "NOTFOUND$")
        message(FATAL_ERROR "No node on PATH when this build was configured. The Claude driver's child-agent trace "
            "check runs its walk under Node: put Node 20.19 or newer on PATH (the fleet's sdk/bin) and configure again.")
    endif()
    if(NOT EXISTS "${AGENTSWALK}")
        message(FATAL_ERROR "${AGENTSWALK} does not exist: build the Claude driver first, with `npm ci && npm run build` "
            "in drivers/claude.")
    endif()
    set(walk_args "${AGENTSWALK}" "${SEED}" "${STEPS}")
    if(FAULTY MATCHES "^(all-tasks|any-run|no-clear|no-busy|no-shells)$")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not all-tasks, any-run, no-clear, no-busy or no-shells")
    endif()
    execute_process(COMMAND "${NODE}" ${walk_args} "${WORK}/ClaudeChildAgentsTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "the Claude driver's ${AGENTSWALK} failed (${walk_rc}): ${walk_out}")
    endif()
    if(NOT EXISTS "${WORK}/ClaudeChildAgentsTraceData.tla")
        message(FATAL_ERROR "${AGENTSWALK} wrote no ClaudeChildAgentsTraceData.tla into ${WORK}")
    endif()
elseif(DEFINED NODEWALK AND NOT "${NODEWALK}" STREQUAL "")
    if(NOT DEFINED NODE OR "${NODE}" STREQUAL "" OR NODE MATCHES "NOTFOUND$")
        message(FATAL_ERROR "No node on PATH when this build was configured. The Claude driver's trace check runs its "
            "walk ${NODEWALK} under Node: put Node 20.19 or newer on PATH (the fleet's sdk/bin) and configure again.")
    endif()
    if(NOT EXISTS "${NODEWALK}")
        message(FATAL_ERROR "${NODEWALK} does not exist: build the Claude driver first, with `npm ci && npm run build` "
            "in drivers/claude.")
    endif()
    set(walk_args "${NODEWALK}" "${SEED}" "${STEPS}")
    if(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        list(APPEND walk_args "--faulty-${FAULTY}")
    endif()
    execute_process(COMMAND "${NODE}" ${walk_args} "${WORK}/${DATA}.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "the Claude driver's ${NODEWALK} failed (${walk_rc}): ${walk_out}")
    endif()
    if(NOT EXISTS "${WORK}/${DATA}.tla")
        message(FATAL_ERROR "${NODEWALK} wrote no ${DATA}.tla into ${WORK}")
    endif()
elseif(DEFINED PYWALK AND NOT "${PYWALK}" STREQUAL "")
    if(NOT PYTHON OR NOT EXISTS "${PYTHON}")
        message(FATAL_ERROR "the rpc driver's walk ${PYWALK} needs python3 3.11 or newer on PATH; found: ${PYTHON}")
    endif()
    if(NOT DEFINED DATA OR "${DATA}" STREQUAL "")
        set(DATA RpcWakeTraceData)
    endif()
    set(walk_args "${PYWALK}" "${SEED}" "${STEPS}" "${WORK}/${DATA}.tla")
    if(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        list(APPEND walk_args "--faulty-${FAULTY}")
    endif()
    get_filename_component(pywalk_dir "${PYWALK}" DIRECTORY)
    # NEXUS_NODE: the node this build was configured with, for a walk that asks the Claude driver too; empty when none.
    set(pywalk_node "")
    if(DEFINED NODE AND NOT NODE MATCHES "NOTFOUND$")
        set(pywalk_node "${NODE}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "NEXUS_NODE=${pywalk_node}" "${PYTHON}" ${walk_args}
        WORKING_DIRECTORY "${pywalk_dir}"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "the rpc driver's ${PYWALK} failed (${walk_rc}): ${walk_out}")
    endif()
    if(NOT EXISTS "${WORK}/${DATA}.tla")
        message(FATAL_ERROR "${PYWALK} wrote no ${DATA}.tla into ${WORK}")
    endif()
elseif(DEFINED SPRINTWALK AND NOT "${SPRINTWALK}" STREQUAL "")
    if(NOT DEFINED GO OR "${GO}" STREQUAL "" OR GO MATCHES "NOTFOUND$")
        message(FATAL_ERROR "No go on PATH or in ~/sdk/bin when this build was configured. nexus_sprint's trace checks "
            "run its walk (tools/sprint walk_test.go) with Go 1.23 or newer: install it, configure again.")
    endif()
    if(DEFINED FAULTY AND NOT FAULTY STREQUAL "" AND NOT FAULTY MATCHES "^(autohook|norehook)$")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not autohook or norehook")
    endif()
    # The module has no dependency: nothing is fetched, and the local Go builds it, with the user's own build cache.
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env GOTOOLCHAIN=local GOPROXY=off GOWORK=off GOENV=off GOFLAGS=-mod=mod
            "NEXUS_SPRINT_HOOK_TRACE=${WORK}/SprintHookTraceData.tla" "NEXUS_TRACE_SEED=${SEED}" "NEXUS_TRACE_STEPS=${STEPS}"
            "NEXUS_TRACE_FAULTY=${FAULTY}" "${GO}" test -count=1 -run "^TestTraceWalk$" .
        WORKING_DIRECTORY "${SPRINTWALK}"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "nexus_sprint's walk failed (${walk_rc}): ${walk_out}")
    endif()
    if(NOT EXISTS "${WORK}/SprintHookTraceData.tla")
        message(FATAL_ERROR "nexus_sprint's walk wrote no SprintHookTraceData.tla into ${WORK}")
    endif()
elseif(DEFINED TSWALK AND NOT "${TSWALK}" STREQUAL "")
    if(NOT DEFINED GO OR "${GO}" STREQUAL "" OR GO MATCHES "NOTFOUND$")
        message(FATAL_ERROR "No go on PATH or in ~/sdk/bin when this build was configured. The Tailscale lifecycle's "
            "trace checks run its walk with Go 1.21 or newer (the fleet's sdk/bin has one): install it, configure again.")
    endif()
    set(walk_args "${SEED}" "${STEPS}" "${WORK}/TailscaleTraceData.tla")
    if(FAULTY STREQUAL "ready" OR FAULTY STREQUAL "url" OR FAULTY STREQUAL "close" OR FAULTY STREQUAL "table" OR
        FAULTY STREQUAL "down" OR FAULTY STREQUAL "stale" OR FAULTY STREQUAL "sticky")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not ready, url, close, table, down, stale or sticky")
    endif()
    # The module has no dependency: nothing is fetched (GOPROXY=off), and the local Go builds it (GOTOOLCHAIN=local),
    # with the user's own build cache (Go locks it, so parallel tests share it safely).
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env GOTOOLCHAIN=local GOPROXY=off GOWORK=off GOENV=off GOFLAGS=-mod=mod
            "${GO}" run ./walk ${walk_args}
        WORKING_DIRECTORY "${TSWALK}"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "the Tailscale lifecycle's walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED CONFIGWALK AND NOT "${CONFIGWALK}" STREQUAL "")
    if(NOT DEFINED GO OR "${GO}" STREQUAL "" OR GO MATCHES "NOTFOUND$")
        message(FATAL_ERROR "No go on PATH or in ~/sdk/bin when this build was configured. The config store's trace "
            "checks run its walk with the Go tools/config builds with (the fleet's sdk/bin has one): install it, "
            "configure again.")
    endif()
    # The module's one dependency is the repository's own (tools/capabilities, a replace): nothing is fetched.
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env GOTOOLCHAIN=local GOPROXY=off GOWORK=off GOENV=off GOFLAGS=-mod=mod
            "NEXUS_CONFIG_TRACE=${WORK}/ConfigJournalTraceData.tla" "NEXUS_CONFIG_TRACE_SEED=${SEED}"
            "NEXUS_CONFIG_TRACE_STEPS=${STEPS}" "${GO}" test -count=1 -run "^TestJournalWalk$" .
        WORKING_DIRECTORY "${CONFIGWALK}"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "the config store's walk failed (${walk_rc}): ${walk_out}")
    endif()
    if(NOT EXISTS "${WORK}/ConfigJournalTraceData.tla")
        message(FATAL_ERROR "the config store's walk wrote no ConfigJournalTraceData.tla into ${WORK}")
    endif()
elseif(DEFINED CREDITWALK)
    execute_process(COMMAND "${CREDITWALK}" --credit-handoff "${CREDITMODE}" "${WORK}/CreditHandoffData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "accounts_walk credit handoff failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED ACCWALK AND NOT "${ACCWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "stay" OR FAULTY STREQUAL "harness" OR FAULTY STREQUAL "instance" OR FAULTY STREQUAL "limit")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not stay, harness, instance or limit")
    endif()
    execute_process(COMMAND "${ACCWALK}" ${walk_args} "${WORK}/AccountsTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "accounts_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED RECONNECTWALK AND NOT "${RECONNECTWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "cached" OR FAULTY STREQUAL "no-reset")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not cached or no-reset")
    endif()
    execute_process(COMMAND "${RECONNECTWALK}" ${walk_args} "${WORK}/ReconnectTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "reconnect_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED RELAYWALK AND NOT "${RELAYWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "resend" OR FAULTY STREQUAL "early-end" OR FAULTY STREQUAL "ack-delivered")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not resend, early-end or ack-delivered")
    endif()
    execute_process(COMMAND "${RELAYWALK}" ${walk_args} "${WORK}/RelayLifeTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "relay_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED SECWALK AND NOT "${SECWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "store-late" OR FAULTY STREQUAL "echo" OR FAULTY STREQUAL "driver" OR
            FAULTY STREQUAL "driver-echo" OR FAULTY STREQUAL "retire-silent")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not store-late, echo, driver, driver-echo or retire-silent")
    endif()
    execute_process(COMMAND "${SECWALK}" ${walk_args} "${WORK}/SecretsTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "secrets_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED SIGNWALK AND NOT "${SIGNWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "claim" OR FAULTY STREQUAL "callback" OR FAULTY STREQUAL "stray" OR FAULTY STREQUAL "stray-replay"
       OR FAULTY STREQUAL "select")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not claim, callback, stray, stray-replay or select")
    endif()
    execute_process(COMMAND "${SIGNWALK}" ${walk_args} "${WORK}/SignInTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "signin_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED PASTEWALK AND NOT "${PASTEWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    # FAULTY here also names the walk: claude (a Claude account, with no fault) and claude-answer (with its fault),
    # device (a Grok account on its vendor's device page) and device-code (with its fault), codex (a Codex account,
    # its claims saying where their windows are) and codex-off (with its fault).
    if(FAULTY STREQUAL "code")
        list(APPEND walk_args "--faulty-code")
    elseif(FAULTY STREQUAL "claude")
        list(APPEND walk_args "--claude")
    elseif(FAULTY STREQUAL "claude-answer")
        list(APPEND walk_args "--claude" "--faulty-answer")
    elseif(FAULTY STREQUAL "device")
        list(APPEND walk_args "--device")
    elseif(FAULTY STREQUAL "device-code")
        list(APPEND walk_args "--device" "--faulty-device")
    elseif(FAULTY STREQUAL "codex")
        list(APPEND walk_args "--codex")
    elseif(FAULTY STREQUAL "codex-off")
        list(APPEND walk_args "--codex" "--faulty-off")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not code, claude, claude-answer, device, device-code, codex or codex-off")
    endif()
    execute_process(COMMAND "${PASTEWALK}" ${walk_args} "${WORK}/SignInPasteTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "signin_paste_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED SUPWALK AND NOT "${SUPWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "turn" OR FAULTY STREQUAL "resume" OR FAULTY STREQUAL "queue" OR FAULTY STREQUAL "setting" OR
            FAULTY STREQUAL "account" OR FAULTY STREQUAL "activity" OR FAULTY STREQUAL "dir" OR
            FAULTY STREQUAL "limit" OR FAULTY STREQUAL "remove" OR FAULTY STREQUAL "unknown" OR
            FAULTY STREQUAL "interrupt" OR FAULTY STREQUAL "recover" OR FAULTY STREQUAL "continue" OR
            FAULTY STREQUAL "switch")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not turn, resume, queue, setting, account, activity, dir, "
            "limit, remove, unknown, interrupt, recover, continue or switch")
    endif()
    if(CHURN)
        list(APPEND walk_args "--ais-churn")
    endif()
    if(REPORTS)
        list(APPEND walk_args "--reports")
    endif()
    if(SWAPS)
        list(APPEND walk_args "--swaps")
    endif()
    if(COMPACTIONS)
        list(APPEND walk_args "--compactions")
    endif()
    execute_process(COMMAND "${SUPWALK}" ${walk_args} "${WORK}/SupervisorTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "supervisor_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(MODULE STREQUAL "AIRenameTrace")
    execute_process(COMMAND "${STRIPWALK}" --rename "${WORK}/AIRenameTraceData.tla"
                    RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "rename walk failed: ${walk_rc} ${walk_out}")
    endif()
elseif(DEFINED STRIPWALK AND NOT "${STRIPWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}" "${AIS}")
    if(FAULTY STREQUAL "forget" OR FAULTY STREQUAL "wait")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not forget or wait")
    endif()
    execute_process(COMMAND "${STRIPWALK}" ${walk_args} "${WORK}/AIStripTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "strip_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED PASSWALK AND NOT "${PASSWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "release-before-flush" OR FAULTY STREQUAL "state-before-flush" OR
            FAULTY STREQUAL "tick-before-flush" OR FAULTY STREQUAL "no-hold" OR FAULTY STREQUAL "release-on-fail")
        list(APPEND walk_args "--fault" "${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not release-before-flush, state-before-flush, "
            "tick-before-flush, no-hold or release-on-fail")
    endif()
    execute_process(COMMAND "${PASSWALK}" ${walk_args} "${WORK}/LoopPassTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "pass_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED GOALWALK AND NOT "${GOALWALK}" STREQUAL "")
    execute_process(COMMAND "${GOALWALK}" "${FAULTY}" "${WORK}/SessionGoalTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_err)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "goal trace failed: ${walk_out} ${walk_err}")
    endif()
elseif(DEFINED ENROLLCANCELWALK AND NOT "${ENROLLCANCELWALK}" STREQUAL "")
    execute_process(COMMAND "${ENROLLCANCELWALK}" "${FAULTY}" "${WORK}/EnrollmentCancelTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "enrollment_cancel_trace failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED LOGINPREPWALK AND NOT "${LOGINPREPWALK}" STREQUAL "")
    execute_process(COMMAND "${LOGINPREPWALK}" "${FAULTY}" "${WORK}/LoginPreparationTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "login_preparation_trace failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED MENUWALK AND NOT "${MENUWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "sideways")
        list(APPEND walk_args --faulty-sideways)
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not sideways")
    endif()
    execute_process(COMMAND "${MENUWALK}" ${walk_args} "${WORK}/AccountMenuTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "account_menu_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED SESSIONMENUWALK AND NOT "${SESSIONMENUWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "sideways" OR FAULTY STREQUAL "click" OR FAULTY STREQUAL "command" OR FAULTY STREQUAL "follow" OR FAULTY STREQUAL "pass")
        list(APPEND walk_args --faulty-${FAULTY})
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not sideways, click, command, follow or pass")
    endif()
    execute_process(COMMAND "${SESSIONMENUWALK}" ${walk_args} "${WORK}/SessionMenuTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "session_menu_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED PANWALK AND NOT "${PANWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "cancel" OR FAULTY STREQUAL "caught")
        list(APPEND walk_args --faulty-${FAULTY})
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not cancel or caught")
    endif()
    execute_process(COMMAND "${PANWALK}" ${walk_args} "${WORK}/TouchPanTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "touch_pan_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED GLIDEWALK AND NOT "${GLIDEWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "keyup" OR FAULTY STREQUAL "pan-end")
        list(APPEND walk_args --faulty-${FAULTY})
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not keyup or pan-end")
    endif()
    execute_process(COMMAND "${GLIDEWALK}" ${walk_args} "${WORK}/GlideTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "glide_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED LINKWALK AND NOT "${LINKWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}" "${WINDOWS}")
    if(FAULTY STREQUAL "applier" OR FAULTY STREQUAL "mirror" OR FAULTY STREQUAL "tail" OR FAULTY STREQUAL "close" OR
            FAULTY STREQUAL "ensure")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not applier, mirror, tail, close or ensure")
    endif()
    execute_process(COMMAND "${LINKWALK}" ${walk_args} "${WORK}/LinkTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "link_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED OVERLAYWALK AND NOT "${OVERLAYWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "hide-unkeyed" OR FAULTY STREQUAL "hotkey-hides" OR FAULTY STREQUAL "strand" OR
            FAULTY STREQUAL "switch-kept")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not hide-unkeyed, hotkey-hides, strand or switch-kept")
    endif()
    execute_process(COMMAND "${OVERLAYWALK}" ${walk_args} "${WORK}/OverlayTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "overlay_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED LOCKWALK AND NOT "${LOCKWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "stale" OR FAULTY STREQUAL "draw" OR FAULTY STREQUAL "idle")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not stale, draw or idle")
    endif()
    execute_process(COMMAND "${LOCKWALK}" ${walk_args} "${WORK}/ClientLockTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "lock_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED WATCHWALK AND NOT "${WATCHWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "aba" OR FAULTY STREQUAL "stale" OR FAULTY STREQUAL "exec")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not aba, stale or exec")
    endif()
    execute_process(COMMAND "${WATCHWALK}" ${walk_args} "${WORK}/TerminalWatchTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "watch_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED BUSDELIVERYWALK)
    set(bus_fault)
    if(DEFINED FAULTY AND NOT "${FAULTY}" STREQUAL "")
        set(bus_fault "--faulty-${FAULTY}")
    endif()
    if(BUSPEERTRACE)
        set(bus_args --peer-roster ${bus_fault} "${WORK}/BusPeerFilterData.tla")
    else()
        set(bus_args ${bus_fault} "${WORK}/BusDeliveryData.tla")
    endif()
    execute_process(COMMAND "${BUSDELIVERYWALK}" ${bus_args}
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "bus_delivery_trace failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED SERVICEWALK)
    execute_process(COMMAND "${SERVICEWALK}" --trace "${WORK}/ManagedServiceTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "managed service trace failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED ATTACHWALK AND NOT "${ATTACHWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}")
    if(FAULTY STREQUAL "sends-loading" OR FAULTY STREQUAL "drops" OR FAULTY STREQUAL "locked")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not sends-loading, drops or locked")
    endif()
    execute_process(COMMAND "${ATTACHWALK}" ${walk_args} "${WORK}/PromptAttachmentsTraceData.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "attachments_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED ATTENTIONWALK AND NOT "${ATTENTIONWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}" "${WORK}/AttentionTraceData.tla")
    if(FAULTY STREQUAL "local" OR FAULTY STREQUAL "nomend" OR FAULTY STREQUAL "postviewed" OR
            FAULTY STREQUAL "keepseen")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not local, nomend, postviewed or keepseen")
    endif()
    execute_process(COMMAND "${ATTENTIONWALK}" ${walk_args}
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "attention_trace failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED IMAGEWALK AND NOT "${IMAGEWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}" "${WORK}/ReplyImagesTraceData.tla")
    if(FAULTY STREQUAL "recheck" OR FAULTY STREQUAL "cap" OR FAULTY STREQUAL "retry")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not recheck, cap or retry")
    endif()
    execute_process(COMMAND "${IMAGEWALK}" ${walk_args}
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "reply_images_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED READYWALK AND NOT "${READYWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}" "${WORK}/AIReadinessTraceData.tla")
    if(FAULTY STREQUAL "stale" OR FAULTY STREQUAL "timed")
        list(APPEND walk_args "--faulty-${FAULTY}")
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not stale or timed")
    endif()
    execute_process(COMMAND "${READYWALK}" ${walk_args}
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "readiness_walk failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED SIMPLEWALK AND NOT "${SIMPLEWALK}" STREQUAL "" AND DEFINED SEEDS AND NOT "${SEEDS}" STREQUAL "")
    # SEEDS: many walks checked in one TLC run. Each entry, <seed> or <seed>:<fault> (the walk with --faulty-<fault>),
    # is one walk of STEPS steps; DATA.tla gets every walk's Trace as one element of Traces, and its entry, as a string,
    # at the same index of Seeds. The spec (InstallTraceSet.tla) checks each trace as the one-trace spec does and names
    # the failing one's entry in TLC's error trace (seed = "<entry>"), which the end of this script reports.
    string(REPLACE "," ";" seed_entries "${SEEDS}")
    set(traces "")
    set(names "")
    set(count 0)
    foreach(entry IN LISTS seed_entries)
        if(NOT entry MATCHES "^([0-9]+)(:([a-z-]+))?$")
            message(FATAL_ERROR "tlc.cmake: SEEDS entry '${entry}' is not <seed> or <seed>:<fault>")
        endif()
        set(walk_args "${CMAKE_MATCH_1}" "${STEPS}" "${WORK}/walk-${count}.tla")
        if(NOT "${CMAKE_MATCH_3}" STREQUAL "")
            list(APPEND walk_args "--faulty-${CMAKE_MATCH_3}")
        endif()
        execute_process(COMMAND "${SIMPLEWALK}" ${walk_args}
            RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
        if(NOT walk_rc EQUAL 0)
            message(FATAL_ERROR "${SIMPLEWALK} failed on SEEDS entry ${entry} (${walk_rc}): ${walk_out}")
        endif()
        file(READ "${WORK}/walk-${count}.tla" one)
        file(REMOVE "${WORK}/walk-${count}.tla")
        string(FIND "${one}" "\nTrace == <<" from)
        string(FIND "${one}" "\n====" to REVERSE)
        if(from EQUAL -1 OR to EQUAL -1 OR to LESS from)
            message(FATAL_ERROR "${SIMPLEWALK} on SEEDS entry ${entry} wrote no `Trace == <<...>>` module ending ====")
        endif()
        math(EXPR from "${from} + 10")
        math(EXPR length "${to} - ${from}")
        string(SUBSTRING "${one}" ${from} ${length} trace)
        if(count GREATER 0)
            string(APPEND traces ",\n")
            string(APPEND names ", ")
        endif()
        string(APPEND traces "${trace}")
        string(APPEND names "\"${entry}\"")
        math(EXPR count "${count} + 1")
    endforeach()
    file(WRITE "${WORK}/${DATA}.tla" "---- MODULE ${DATA} ----\n"
        "\\* ${count} walks of ${SIMPLEWALK}, ${STEPS} steps each.\n"
        "Seeds == <<${names}>>\nTraces == <<\n${traces}\n>>\n====\n")
    message("${count} walks of ${SIMPLEWALK} in ${DATA}.tla: ${SEEDS}")
    set(seeds_count ${count})
elseif(DEFINED SIMPLEWALK AND NOT "${SIMPLEWALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}" "${WORK}/${DATA}.tla")
    if(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        list(APPEND walk_args "--faulty-${FAULTY}")
    endif()
    execute_process(COMMAND "${SIMPLEWALK}" ${walk_args}
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 60)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "${SIMPLEWALK} failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED PICKERWALK)
    set(walk_args "${WORK}/AccountPickerTraceData.tla")
    if(FAULTY STREQUAL "cancel")
        list(APPEND walk_args --faulty-cancel)
    endif()
    execute_process(COMMAND "${PICKERWALK}" ${walk_args}
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "account_picker_trace failed (${walk_rc}): ${walk_out}")
    endif()
elseif(DEFINED WALK AND NOT "${WALK}" STREQUAL "")
    set(walk_args "${SEED}" "${STEPS}" "${AIS}")
    if(FAULTY STREQUAL "send")
        list(APPEND walk_args --faulty)
    elseif(FAULTY STREQUAL "queue")
        list(APPEND walk_args --faulty-queue)
    elseif(FAULTY STREQUAL "move")
        list(APPEND walk_args --faulty-move)
    elseif(FAULTY STREQUAL "queue-cap")
        list(APPEND walk_args --faulty-queue-cap)
    elseif(FAULTY STREQUAL "send-trim")
        list(APPEND walk_args --faulty-send-trim)
    elseif(FAULTY STREQUAL "send-dedup")
        list(APPEND walk_args --faulty-send-dedup)
    elseif(FAULTY STREQUAL "close")
        list(APPEND walk_args --faulty-close)
    elseif(FAULTY STREQUAL "board-move")
        list(APPEND walk_args --faulty-board-move)
    elseif(FAULTY STREQUAL "board-close")
        list(APPEND walk_args --faulty-board-close)
    elseif(FAULTY STREQUAL "add-board")
        list(APPEND walk_args --faulty-add-board)
    elseif(FAULTY STREQUAL "remove-board")
        list(APPEND walk_args --faulty-remove-board)
    elseif(FAULTY STREQUAL "close-fallback")
        list(APPEND walk_args --faulty-close-fallback)
    elseif(FAULTY STREQUAL "remove-ai")
        list(APPEND walk_args --faulty-remove-ai)
    elseif(FAULTY STREQUAL "before")
        list(APPEND walk_args --faulty-before)
    elseif(DEFINED FAULTY AND NOT FAULTY STREQUAL "")
        message(FATAL_ERROR "tlc.cmake: FAULTY is ${FAULTY}, not send, queue, move, queue-cap, send-trim, send-dedup, "
            "close, board-move, board-close, close-fallback, remove-ai, add-board, remove-board or before")
    endif()
    if(DEFINED BOARDS AND NOT "${BOARDS}" STREQUAL "")
        list(APPEND walk_args --boards "${BOARDS}")
    endif()
    if(CHURN)
        list(APPEND walk_args --ais-churn)
    endif()
    if(BOARDCHURN)
        list(APPEND walk_args --boards-churn)
    endif()
    if(NOT DEFINED DATA OR "${DATA}" STREQUAL "")
        set(DATA WindowTraceData)
    endif()
    if(PLUGINTRACE)
        set(walk_args --plugin-tabs)
    endif()
    execute_process(COMMAND "${WALK}" ${walk_args} "${WORK}/${DATA}.tla"
        RESULT_VARIABLE walk_rc OUTPUT_VARIABLE walk_out ERROR_VARIABLE walk_out TIMEOUT 30)
    message("${walk_out}")
    if(NOT walk_rc EQUAL 0)
        message(FATAL_ERROR "trace_walk failed (${walk_rc}): ${walk_out}")
    endif()
endif()

# What the walk wrote: every module in WORK that is not a copy of a model's.
file(GLOB work_modules "${WORK}/*.tla")
set(compact_files)
foreach(module_file IN LISTS work_modules)
    get_filename_component(module_name "${module_file}" NAME)
    if(NOT EXISTS "${MODELS}/${module_name}" AND NOT EXISTS "${MODELS}/witnesses/${module_name}")
        list(APPEND compact_files "${module_file}")
    endif()
endforeach()
include("${CMAKE_CURRENT_LIST_DIR}/tla-compact.cmake")

if(NOT DEFINED CAP OR "${CAP}" STREQUAL "")
    set(CAP 60)
endif()
# CAP 0 (NEXUS_TLC_UNCAPPED, the nightly): no cap, and TLC runs until it finishes.
set(cap_arg)
if(CAP GREATER 0)
    set(cap_arg TIMEOUT ${CAP})
endif()
include("${CMAKE_CURRENT_LIST_DIR}/tlc-workers.cmake")
set(jvm ${tlc_jvm} "-DTLA-Library=${tla_library}")
set(flags -workers ${tlc_workers} -metadir "${WORK}/meta" -config "${cfg_name}")
if(NOCHECK_DEADLOCK)
    list(APPEND flags -deadlock)
endif()

execute_process(
    COMMAND "${java}" ${jvm} "-Djava.io.tmpdir=${WORK}/tmp" -cp "${jar}" tlc2.TLC ${flags} "${MODULE}.tla"
    WORKING_DIRECTORY "${WORK}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out ${cap_arg})
file(WRITE "${WORK}/tlc.log" "${out}")

string(REGEX MATCH "generated, [0-9,]+ distinct states found" states "${out}")
string(REGEX MATCH "Finished in [^\n]*" took "${out}")
message("${MODULE} ${cfg_name}: exit ${rc}; ${states}; ${took}; log ${WORK}/tlc.log")

if(EXPECT STREQUAL "pass")
    if(NOT rc EQUAL 0 OR NOT out MATCHES "Model checking completed. No error has been found.")
        message(FATAL_ERROR "expected no error, TLC exit ${rc}:\n${out}")
    endif()
    # A spec with no initial state checks nothing and TLC still says "No error": a trace check whose walk's first
    # record is no initial state of the spec passed that way (InstallTrace.tla, its first pc made "bogus": 0 initial
    # states, no error; 2026-12-04). No passing check of a models-pr build has none (1,747 logs read).
    if(NOT out MATCHES "Finished computing initial states: [1-9][0-9,]* distinct state")
        message(FATAL_ERROR "TLC found no initial state, so it checked nothing:\n${out}")
    endif()
elseif(EXPECT STREQUAL "invariant")
    if(NOT out MATCHES "Invariant ${PROPERTY} is violated")
        message(FATAL_ERROR "expected invariant ${PROPERTY} to be violated, TLC exit ${rc}:\n${out}")
    endif()
elseif(EXPECT STREQUAL "action")
    if(NOT out MATCHES "Action property ${PROPERTY} [^\n]*is violated")
        message(FATAL_ERROR "expected action property ${PROPERTY} to be violated, TLC exit ${rc}:\n${out}")
    endif()
elseif(EXPECT STREQUAL "liveness")
    # TLC 1.8's wording names the property ("Temporal property P was violated"); older builds say "properties were".
    if(NOT out MATCHES "Temporal propert(ies were|y [^\n]* was) violated")
        message(FATAL_ERROR "expected a temporal property to be violated, TLC exit ${rc}:\n${out}")
    endif()
elseif(EXPECT STREQUAL "deadlock")
    if(NOT out MATCHES "Deadlock reached")
        message(FATAL_ERROR "expected a deadlock, TLC exit ${rc}:\n${out}")
    endif()
else()
    message(FATAL_ERROR "tlc.cmake: EXPECT is ${EXPECT}, not pass, invariant, action, liveness or deadlock")
endif()
# SEEDS: the trace TLC found wrong is named by its entry, and PLANTED, the entry of a faulty walk planted among them,
# must be the one named (the run that must fail fails for the planted trace, not another).
if(DEFINED SEEDS AND NOT "${SEEDS}" STREQUAL "")
    string(REGEX MATCH "seed = \"([^\"]*)\"" named "${out}")
    if(named)
        message("the trace TLC found wrong: SEEDS entry ${CMAKE_MATCH_1}")
    endif()
    # Every trace is checked: each starts in exactly one initial state (its first record pins every variable), so a
    # passing run has one initial state a walk. A trace whose first record is no initial state of the spec would add
    # none and pass unchecked; this refuses that.
    if(EXPECT STREQUAL "pass")
        string(REGEX MATCH "Finished computing initial states: ([0-9,]+) distinct state" inits "${out}")
        string(REPLACE "," "" inits_n "${CMAKE_MATCH_1}")
        if(NOT inits OR NOT inits_n EQUAL seeds_count)
            message(FATAL_ERROR "expected ${seeds_count} initial states, one a walk; TLC found '${inits_n}', so a "
                "trace was not checked:\n${out}")
        endif()
    endif()
    if(DEFINED PLANTED AND NOT "${PLANTED}" STREQUAL "")
        if(NOT named OR NOT CMAKE_MATCH_1 STREQUAL PLANTED)
            message(FATAL_ERROR "expected the planted trace ${PLANTED} to be named in TLC's error trace; named: "
                "'${CMAKE_MATCH_1}':\n${out}")
        endif()
    endif()
endif()
message("${MODULE} ${cfg_name}: as expected (${EXPECT} ${PROPERTY})")
