# The tests of the window's code. Those of its logic need NEXUS_WINDOW_LOGIC (CMakeLists.txt: it starts processes
# through Prax's lib/process); the hitch detector's, the settings files' and the board scroller's build everywhere, native
# Windows included; those that draw or set text need NEXUS_WINDOW.
# Reply paragraphs do not leave one short word on the last line (src/reply_orphan.h). Pure logic, no window.
add_executable(nexus_reply_orphan_tests test_reply_orphan.cpp)
target_include_directories(nexus_reply_orphan_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_options(nexus_reply_orphan_tests PRIVATE ${NEXUS_WARNINGS})
add_test(NAME reply_orphan_unit COMMAND nexus_reply_orphan_tests)
set_tests_properties(reply_orphan_unit PROPERTIES LABELS unit)

# No test shows a window, takes the keyboard focus or plays a sound on the machine it runs on, which may be a person's
# screen (display_guard.h): every test that reaches the window server refuses without NEXUS_TEST_DISPLAY=1, which only
# the nightly's Mac jobs set. The scan finds each such test by its calls; the planted copies (a test with its guard
# removed, C++ and Python) must be found.
add_test(NAME window_unit_display_guard_scan COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/display_guard_scan.cmake)
set_tests_properties(window_unit_display_guard_scan PROPERTIES LABELS unit)
foreach(plant test_platform_priority.mm client_reload_mac.py)
    string(MAKE_C_IDENTIFIER ${plant} plantName)
    add_test(NAME window_unit_display_guard_planted_${plantName} COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR}
        -DPLANT=tests/window/${plant} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/display_guard_planted_${plantName}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/display_guard_scan.cmake)
    set_tests_properties(window_unit_display_guard_planted_${plantName} PROPERTIES LABELS unit)
endforeach()

# No toolkit dialogs (dialog_guard_scan.cmake): in src/ nothing names Prax's titled dialog, its command palette or the
# old dialogCard, and prKitModal is called once, inside modalLayer. The planted copy (a prKitDialog and a second
# prKitModal at the end of a file) must be found.
add_test(NAME window_unit_dialog_guard COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/dialog_guard_scan.cmake)
set_tests_properties(window_unit_dialog_guard PROPERTIES LABELS unit)
add_test(NAME window_unit_dialog_guard_planted COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR}
    -DPLANT=src/frame_host.cpp -DWORK=${CMAKE_CURRENT_BINARY_DIR}/dialog_guard_planted
    -P ${CMAKE_CURRENT_SOURCE_DIR}/dialog_guard_scan.cmake)
set_tests_properties(window_unit_dialog_guard_planted PROPERTIES LABELS unit)

if(NEXUS_WINDOW_LOGIC)
    # The window's unit tests: pure logic only (no OS, no clock, no window, no network).
    add_executable(nexus_window_tests test_window.cpp)
    target_compile_options(nexus_window_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_window_tests PRIVATE nexus_window_logic nexus_sync)
    add_test(NAME window_unit COMMAND nexus_window_tests)
    set_tests_properties(window_unit PROPERTIES LABELS unit)

    # The window with no applied policy bundle is the shipped profile's (stock_window_test.cpp). Pure logic; it needs
    # the view (NEXUS_WINDOW).
    if(TARGET nexus_view)
        add_executable(nexus_stock_window_tests stock_window_test.cpp)
        target_compile_options(nexus_stock_window_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_stock_window_tests PRIVATE nexus_view)
        add_test(NAME stock_window_unit COMMAND nexus_stock_window_tests)
        set_tests_properties(stock_window_unit PROPERTIES LABELS unit)

        # A client policy edit reaches the running window at its next update, and a bad one is refused with the last
        # good policy kept (live_policy_test.cpp). No thread of its own, no clock, no network; its bundles are files in
        # its own working directory.
        add_executable(nexus_live_policy_tests live_policy_test.cpp)
        target_compile_options(nexus_live_policy_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_live_policy_tests PRIVATE nexus_view)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/live_policy)
        add_test(NAME live_policy_unit COMMAND nexus_live_policy_tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/live_policy)
        set_tests_properties(live_policy_unit PROPERTIES LABELS unit)

        # The person's customization layer (src/ui_layer.h): a set is live at the next update, a bad one refused with
        # the last good kept, a locked rule never set, undo restores, every change logged (ui_layer_test.cpp). No thread
        # of its own, no clock, no network; its files are in its own working directory.
        add_executable(nexus_ui_layer_tests ui_layer_test.cpp)
        target_compile_options(nexus_ui_layer_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_ui_layer_tests PRIVATE nexus_view)
        # nexus_ui through the server's answer (src/server/ui_call.h), where the build has the server's parts.
        if(TARGET nexus_ui_call)
            target_link_libraries(nexus_ui_layer_tests PRIVATE nexus_ui_call)
            target_compile_definitions(nexus_ui_layer_tests PRIVATE NEXUS_UI_CALL=1)
        endif()
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ui_layer)
        add_test(NAME ui_layer_unit COMMAND nexus_ui_layer_tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ui_layer)
        set_tests_properties(ui_layer_unit PROPERTIES LABELS unit)

        # The client UI bundle from the server, the window's side (src/client_bundle.h): checked by the window's own
        # validator before it is written, written whole when taken, refused and never written, the person's own edit and
        # layer kept (client_bundle_test.cpp). No thread, no clock, no network; its files are in its own working directory.
        add_executable(nexus_client_bundle_tests client_bundle_test.cpp)
        target_compile_options(nexus_client_bundle_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_client_bundle_tests PRIVATE nexus_view)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/client_bundle)
        add_test(NAME client_bundle_unit COMMAND nexus_client_bundle_tests
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/client_bundle)
        set_tests_properties(client_bundle_unit PROPERTIES LABELS unit)

        # The same, through the real server and the window's real link, with nothing polling the link: a hidden window
        # takes the server's UI (client_bundle_functional.cpp).
        if(TARGET nexus_link AND NEXUS_SERVER_PROGRAM)
            add_executable(nexus_client_bundle_functional client_bundle_functional.cpp)
            target_compile_options(nexus_client_bundle_functional PRIVATE ${NEXUS_WARNINGS})
            target_link_libraries(nexus_client_bundle_functional PRIVATE nexus_view nexus_link)
            add_test(NAME window_functional_client_bundle_hidden COMMAND nexus_client_bundle_functional
                ${NEXUS_SERVER_PROGRAM} ${CMAKE_CURRENT_BINARY_DIR}/client-bundle-functional)
            set_tests_properties(window_functional_client_bundle_hidden PROPERTIES LABELS functional TIMEOUT 120)
        endif()

        # The travel keys and commands in the shipped profile, through the window's own validator (travel_keys_test.cpp):
        # no account switch on the arrows (a person's own keys only), output selection on Shift+arrows, /account. Pure
        # logic; a person's layer is given as text, and the absent bundle it names is in its own working directory.
        add_executable(nexus_travel_keys_tests travel_keys_test.cpp)
        target_compile_options(nexus_travel_keys_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_travel_keys_tests PRIVATE nexus_view)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/travel_keys)
        add_test(NAME travel_keys_unit COMMAND nexus_travel_keys_tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/travel_keys)
        set_tests_properties(travel_keys_unit PROPERTIES LABELS unit)

        # Mac mode (edit_keys_test.cpp, src/edit_keys.h): every editing chord of a text field with the setting on and off,
        # for Linux and Windows, macOS unchanged; and the shipped policy's keys in each mode. Pure logic; a person's layer
        # is given as text, and the absent bundle it names is in its own working directory.
        add_executable(nexus_edit_keys_tests edit_keys_test.cpp)
        target_compile_options(nexus_edit_keys_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_edit_keys_tests PRIVATE nexus_view)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/edit_keys)
        add_test(NAME edit_keys_unit COMMAND nexus_edit_keys_tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/edit_keys)
        set_tests_properties(edit_keys_unit PROPERTIES LABELS unit)

        # The model and effort keys in the shipped profile (model_effort_keys_test.cpp): Command+M and Command+E open
        # the pickers, and a repeat steps through the choices. Pure logic.
        add_executable(nexus_model_effort_keys_tests model_effort_keys_test.cpp)
        target_compile_options(nexus_model_effort_keys_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_model_effort_keys_tests PRIVATE nexus_view)
        add_test(NAME model_effort_keys_unit COMMAND nexus_model_effort_keys_tests)
        set_tests_properties(model_effort_keys_unit PROPERTIES LABELS unit)

        # The touch forms of the keys (touch_keys_test.cpp): each account menu row runs its key's binding in the
        # shipped profile (Command-H, Command-M, Command-E). Pure logic.
        add_executable(nexus_touch_keys_tests touch_keys_test.cpp)
        target_compile_options(nexus_touch_keys_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_touch_keys_tests PRIVATE nexus_view)
        add_test(NAME touch_keys_unit COMMAND nexus_touch_keys_tests)
        set_tests_properties(touch_keys_unit PROPERTIES LABELS unit)

        # Typing never waits on the client rules (keystroke_rules_test.cpp): a plain keystroke runs no Starlark, a
        # command draft and Enter's chords are decided as before. Pure logic.
        add_executable(nexus_keystroke_rules_tests keystroke_rules_test.cpp)
        target_compile_options(nexus_keystroke_rules_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_keystroke_rules_tests PRIVATE nexus_view)
        add_test(NAME keystroke_rules_unit COMMAND nexus_keystroke_rules_tests)
        set_tests_properties(keystroke_rules_unit PROPERTIES LABELS unit)

        # The reading features' logic: quotes, bus lines, the find bar's matches (reading_test.cpp). Pure logic.
        add_executable(nexus_reading_tests reading_test.cpp)
        target_compile_options(nexus_reading_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_reading_tests PRIVATE nexus_view)
        add_test(NAME reading_unit COMMAND nexus_reading_tests)
        set_tests_properties(reading_unit PROPERTIES LABELS unit)

        # The links the prompt and the tool lines show, found as the bubbles find them (chat_markdown.h chatLinks).
        add_executable(nexus_chat_links_tests test_chat_links.cpp)
        target_compile_options(nexus_chat_links_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_chat_links_tests PRIVATE nexus_view)
        add_test(NAME chat_links_unit COMMAND nexus_chat_links_tests)
        set_tests_properties(chat_links_unit PROPERTIES LABELS unit)
    endif()

    # The terminal tabs whose shells run on the server (src/remote_terminals.h, the iOS app's): through a fake link,
    # with no screen drawn. Pure logic; it needs the view (NEXUS_WINDOW), which Linux does not build.
    if(TARGET nexus_view)
        add_executable(nexus_remote_terminals_tests test_remote_terminals.cpp
            ${PROJECT_SOURCE_DIR}/src/remote_terminals.cpp)
        target_compile_options(nexus_remote_terminals_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_remote_terminals_tests PRIVATE nexus_view nexus_sync prax::studio_terminal
            prax::vterm)
        add_test(NAME remote_terminals_unit COMMAND nexus_remote_terminals_tests)
        set_tests_properties(remote_terminals_unit PROPERTIES LABELS unit)
    endif()

    # The server a window asks for where nothing names one (src/server_choice.h): the address's checks, server.txt and
    # the kept server through a store in memory. Pure logic.
    add_executable(nexus_server_choice_tests test_server_choice.cpp)
    target_compile_options(nexus_server_choice_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_server_choice_tests PRIVATE nexus_window_logic)
    add_test(NAME server_choice_unit COMMAND nexus_server_choice_tests)
    set_tests_properties(server_choice_unit PROPERTIES LABELS unit)

    # A terminal tab's label in ssh (src/remote.h): the destination's parsing and matching, the machine list through a fake
    # command runner, and the label across sessions. Pure logic.
    add_executable(nexus_remote_tests test_remote.cpp)
    target_compile_options(nexus_remote_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_remote_tests PRIVATE nexus_window_logic)
    add_test(NAME remote_unit COMMAND nexus_remote_tests)
    set_tests_properties(remote_unit PROPERTIES LABELS unit)

    # The sprint tab's logic (src/sprint.h): the board's address from the sprint's record through a fake command runner,
    # event routing, and the page's prelude and style as text. Pure logic.
    add_executable(nexus_sprint_tests test_sprint.cpp)
    target_compile_options(nexus_sprint_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_sprint_tests PRIVATE nexus_window_logic)
    add_test(NAME sprint_unit COMMAND nexus_sprint_tests)
    set_tests_properties(sprint_unit PROPERTIES LABELS unit)

    # The window's home and config (src/client_home.h): the home from HOME, and the config's parsing. Pure logic.
    add_executable(nexus_client_home_tests test_client_home.cpp)
    target_compile_options(nexus_client_home_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_client_home_tests PRIVATE nexus_window_logic)
    add_test(NAME client_home_unit COMMAND nexus_client_home_tests)
    set_tests_properties(client_home_unit PROPERTIES LABELS unit)

    # /restart's rules (src/client_restart.h): restart.txt, the drafts carried, the arguments, and the handshake over
    # fake ports. Pure logic.
    add_executable(nexus_client_restart_tests test_client_restart.cpp)
    target_compile_options(nexus_client_restart_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_client_restart_tests PRIVATE nexus_window_logic)
    add_test(NAME client_restart_unit COMMAND nexus_client_restart_tests)
    set_tests_properties(client_restart_unit PROPERTIES LABELS unit)

    # The attachment upload's command (src/command.h receiveCommand): through wsl.exe on Windows. Pure logic.
    add_executable(nexus_receive_command_tests test_receive_command.cpp)
    target_compile_options(nexus_receive_command_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_receive_command_tests PRIVATE nexus_window_logic)
    add_test(NAME receive_command_unit COMMAND nexus_receive_command_tests)
    set_tests_properties(receive_command_unit PROPERTIES LABELS unit)

    # Where the window finds ssh and wsl.exe (src/launch_paths.h): full paths only, and a missing one said loudly. Pure
    # logic, its lookups injected.
    add_executable(nexus_launch_paths_tests test_launch_paths.cpp)
    target_compile_options(nexus_launch_paths_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_launch_paths_tests PRIVATE nexus_window_logic nexus_terminal_launch)
    add_test(NAME launch_paths_unit COMMAND nexus_launch_paths_tests)
    set_tests_properties(launch_paths_unit PROPERTIES LABELS unit)

    # Running a command (src/command.h runCommand): real child processes and a real clock.
    add_executable(nexus_command_tests test_command.cpp)
    target_compile_options(nexus_command_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_command_tests PRIVATE nexus_window_logic)
    add_test(NAME window_command COMMAND nexus_command_tests)
    set_tests_properties(window_command PROPERTIES LABELS functional TIMEOUT 30)

    # The tab order's file store: a real file, in a directory of the test's own; and the window's home, ~/.nexus/client,
    # under a HOME inside that directory.
    add_executable(nexus_tab_order_file_tests test_tab_order_file.cpp)
    target_compile_options(nexus_tab_order_file_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_tab_order_file_tests PRIVATE nexus_window_logic)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/tab_order_file)
    add_test(NAME tab_order_file COMMAND nexus_tab_order_file_tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/tab_order_file)
    set_tests_properties(tab_order_file PROPERTIES LABELS functional TIMEOUT 30)

    # The kept drafts' file and its lock (tab_order.h KeptDraftsStore): real files in a directory of the test's own,
    # two windows of one server, two servers, and processes changing the file at once, on every desktop.
    add_executable(nexus_kept_drafts_functional kept_drafts_functional.cpp)
    target_compile_options(nexus_kept_drafts_functional PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_kept_drafts_functional PRIVATE nexus_window_logic nexus_sync)
    foreach(case two_windows two_servers racing)
        add_test(NAME window_functional_kept_drafts_${case} COMMAND nexus_kept_drafts_functional
                 ${CMAKE_CURRENT_BINARY_DIR}/kept-drafts-${case} ${case})
        set_tests_properties(window_functional_kept_drafts_${case} PROPERTIES LABELS functional TIMEOUT 30)
    endforeach()
    if(NOT WIN32)
        # The file's change synced with its name, seen by the preloaded shim (tests/fs_fault_shim.c): Linux only.
        if(TARGET nexus_fs_fault_shim)
            add_dependencies(nexus_kept_drafts_functional nexus_fs_fault_shim)
            add_test(NAME window_functional_kept_drafts_durable COMMAND nexus_kept_drafts_functional
                     ${CMAKE_CURRENT_BINARY_DIR}/kept-drafts-durable durable)
            set_tests_properties(window_functional_kept_drafts_durable PROPERTIES LABELS functional TIMEOUT 30
                ENVIRONMENT "LD_PRELOAD=$<TARGET_FILE:nexus_fs_fault_shim>;NEXUS_SHIM_DIR_SYNCS=${CMAKE_CURRENT_BINARY_DIR}/kept-drafts-durable.syncs")
        endif()
    endif()
endif()

# The overlay's toggle (src/overlay_toggle.h), the Linux window's hotkey: its socket, for real, in a directory of its own
# under nexus::socketTempRoot (/tmp, or a CI runner's own short TMPDIR). No Prax and no window, so it runs wherever nexus-server does, and so in every Linux job.
if(NEXUS_SERVER_PARTS)
    find_package(Threads REQUIRED)
    add_executable(nexus_overlay_toggle_test overlay_toggle_test.cpp ${PROJECT_SOURCE_DIR}/src/overlay_toggle.cpp)
    target_include_directories(nexus_overlay_toggle_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_options(nexus_overlay_toggle_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_overlay_toggle_test PRIVATE Threads::Threads)
    add_test(NAME window_functional_overlay_toggle COMMAND nexus_overlay_toggle_test)
    set_tests_properties(window_functional_overlay_toggle PROPERTIES LABELS functional TIMEOUT 30)
endif()

# The Linux window's notifications (src/desktop_notify.h): the D-Bus messages and what the answers mean, over a fake bus.
# Pure logic, so it runs wherever a POSIX build does. The functional test is the same code on a real bus, a private
# dbus-daemon in the test's own directory, beside the Linux window, whose desktop has one (never a skip: with no
# dbus-daemon on PATH it fails and says so).
if(NOT WIN32)
    add_executable(nexus_desktop_notify_test desktop_notify_test.cpp ${PROJECT_SOURCE_DIR}/src/desktop_notify.cpp)
    target_include_directories(nexus_desktop_notify_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_options(nexus_desktop_notify_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_desktop_notify_test PRIVATE Threads::Threads)
    add_test(NAME window_unit_desktop_notify COMMAND nexus_desktop_notify_test)
    set_tests_properties(window_unit_desktop_notify PROPERTIES LABELS unit TIMEOUT 30)
endif()
if(NEXUS_WINDOW AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(nexus_desktop_notify_functional desktop_notify_functional.cpp
        ${PROJECT_SOURCE_DIR}/src/desktop_notify.cpp)
    target_include_directories(nexus_desktop_notify_functional PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_options(nexus_desktop_notify_functional PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_desktop_notify_functional PRIVATE Threads::Threads)
    set(desktop_notify_dir ${CMAKE_CURRENT_BINARY_DIR}/desktop_notify_functional)
    file(MAKE_DIRECTORY ${desktop_notify_dir})
    add_test(NAME window_functional_desktop_notify COMMAND nexus_desktop_notify_functional
        WORKING_DIRECTORY ${desktop_notify_dir})
    set_tests_properties(window_functional_desktop_notify PROPERTIES LABELS functional TIMEOUT 30)
endif()

# The hotkey through the GlobalShortcuts portal (src/hotkey_portal.h), on Linux: its pure parts as a unit test, and the
# portal's conversation over a private dbus-daemon with a fake portal as a functional one (sd-bus is loaded at run
# time, src/dbus_linux.h, so neither needs a development package). The functional test is the window's build's (a
# desktop, which has dbus-daemon); a window build without dbus-daemon is a configure error, never a test left out.
if(NEXUS_SERVER_PARTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(nexus_hotkey_portal_test hotkey_portal_test.cpp ${PROJECT_SOURCE_DIR}/src/hotkey_portal.cpp
        ${PROJECT_SOURCE_DIR}/src/dbus_linux.cpp)
    target_include_directories(nexus_hotkey_portal_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_options(nexus_hotkey_portal_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_hotkey_portal_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    add_test(NAME window_unit_hotkey_portal COMMAND nexus_hotkey_portal_test unit)
    set_tests_properties(window_unit_hotkey_portal PROPERTIES LABELS unit TIMEOUT 30)
    if(NEXUS_WINDOW)
        find_program(NEXUS_DBUS_DAEMON dbus-daemon)
        if(NOT NEXUS_DBUS_DAEMON)
            message(FATAL_ERROR "nexus: the Linux window's build tests its hotkey portal over a private dbus-daemon, "
                "which was not found (on Ubuntu: apt install dbus-daemon)")
        endif()
        add_test(NAME window_functional_hotkey_portal COMMAND nexus_hotkey_portal_test functional ${NEXUS_DBUS_DAEMON})
        set_tests_properties(window_functional_hotkey_portal PROPERTIES LABELS functional TIMEOUT 60)
    endif()
endif()

# Undo close for terminal tabs (src/terminal_undo.h): which closed terminal Command-Shift-T brings back, and when a
# kept shell ends, with time as an argument. Pure logic, on every platform.
add_executable(nexus_terminal_undo_tests test_terminal_undo.cpp)
target_compile_options(nexus_terminal_undo_tests PRIVATE ${NEXUS_WARNINGS})
target_include_directories(nexus_terminal_undo_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME terminal_undo_unit COMMAND nexus_terminal_undo_tests)
set_tests_properties(terminal_undo_unit PROPERTIES LABELS unit)

# What a terminal tab's shell is (src/terminal_launch.h): the login shell, or on Windows a WSL2 bash, and what the probe
# of WSL2 means, from made-up results. Pure logic, on every platform.
add_executable(nexus_terminal_launch_tests test_terminal_launch.cpp)
target_compile_options(nexus_terminal_launch_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_terminal_launch_tests PRIVATE nexus_terminal_launch nexus_foreground)
add_test(NAME terminal_launch_unit COMMAND nexus_terminal_launch_tests)
set_tests_properties(terminal_launch_unit PROPERTIES LABELS unit)

# What a terminal tab's label reads of its shell's foreground process (src/foreground.h, src/wsl_foreground.h): a /proc
# stat line, a cmdline, and the life of the WSL2 helper that reads them on Windows. Pure logic, on every platform.
add_executable(nexus_foreground_tests test_foreground.cpp)
target_compile_options(nexus_foreground_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_foreground_tests PRIVATE nexus_foreground)
add_test(NAME foreground_unit COMMAND nexus_foreground_tests)
set_tests_properties(foreground_unit PROPERTIES LABELS unit)

# The foreground process of a real pseudoterminal, on macOS (sysctl) and Linux (/proc): real processes and real time.
# Windows' is read through WSL2 in wsl2_terminal. Not on iOS or Android: the system starts no process for an app, and
# neither has terminal tabs (docs/ios.md, "What iOS leaves out, by design"; src/build_parts.h).
if(NOT WIN32 AND NOT NEXUS_IOS AND NOT NEXUS_ANDROID)
    add_executable(nexus_foreground_functional foreground_functional.cpp)
    target_compile_options(nexus_foreground_functional PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_foreground_functional PRIVATE nexus_foreground)
    if(NOT APPLE)
        target_link_libraries(nexus_foreground_functional PRIVATE util)
    endif()
    add_test(NAME foreground_functional COMMAND nexus_foreground_functional)
    set_tests_properties(foreground_functional PROPERTIES LABELS functional TIMEOUT 30)
endif()

# Synchronization of a terminal tab's foreground process group between the background poll thread and the frame thread
# (src/terminal_watch.h, models/TerminalWatch.tla). Pure logic, on every platform.
add_executable(nexus_terminal_watch_tests test_terminal_watch.cpp)
target_compile_options(nexus_terminal_watch_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_terminal_watch_tests PRIVATE nexus_terminal_watch)
add_test(NAME terminal_watch_unit COMMAND nexus_terminal_watch_tests)
set_tests_properties(terminal_watch_unit PROPERTIES LABELS unit)

# A Windows terminal tab's shell for real: the probe through wsl.exe and the launch line on a Windows pseudoconsole
# through Prax's lib/process, in the default WSL2 distribution of the user who runs it. A functional test (processes,
# WSL2, real time), Windows only, labelled wsl2_terminal as well: Windows services (such as CI runners under NETWORK
# SERVICE) have no WSL2 distribution, so CI runs it from inside captain's WSL2 through interop instead, as the user
# whose distribution that is (.github/workflows/ci.yml, wsl2-terminal).
if(WIN32)
    add_executable(nexus_wsl2_terminal_tests test_wsl2_terminal.cpp)
    target_compile_options(nexus_wsl2_terminal_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_wsl2_terminal_tests PRIVATE nexus_terminal_launch nexus_foreground prax::process prax::core)
    add_test(NAME wsl2_terminal COMMAND nexus_wsl2_terminal_tests)
    set_tests_properties(wsl2_terminal PROPERTIES LABELS "functional;wsl2_terminal" TIMEOUT 120)
endif()

# The window's error log on Windows (src/platform_win.cpp): appended to, and readable by another program while the
# window holds it. A file in the test's own directory.
if(WIN32)
    add_executable(nexus_error_log_win_tests test_error_log_win.cpp ../../src/platform_win.cpp)
    target_compile_options(nexus_error_log_win_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_error_log_win_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_error_log_win_tests PRIVATE prax::surface nexus_model shell32)
    add_test(NAME error_log_win_unit COMMAND nexus_error_log_win_tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(error_log_win_unit PROPERTIES LABELS unit)
endif()

# The hitch detector (src/hitch.h): the budget, phases, the ring and the log on a fake clock. Pure logic.
add_executable(nexus_hitch_tests test_hitch.cpp)
target_compile_options(nexus_hitch_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_hitch_tests PRIVATE nexus_hitch)
add_test(NAME hitch_unit COMMAND nexus_hitch_tests)
set_tests_properties(hitch_unit PROPERTIES LABELS unit)

# The UI voice's session (src/ui_audio_session.h): a refused output, a lost one, quiet, on a fake clock. Pure logic.
add_executable(nexus_ui_audio_session_tests test_ui_audio_session.cpp)
target_compile_options(nexus_ui_audio_session_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_ui_audio_session_tests PRIVATE nexus_ui_audio_session)
add_test(NAME ui_audio_session_unit COMMAND nexus_ui_audio_session_tests)
set_tests_properties(ui_audio_session_unit PROPERTIES LABELS unit)

# Which conversations are quiet (src/sound_choices.h), for every client's sounds (src/ui_sounds.h). Pure logic.
add_executable(nexus_sound_choices_tests test_sound_choices.cpp)
target_compile_options(nexus_sound_choices_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_sound_choices_tests PRIVATE nexus_sound_choices)
add_test(NAME sound_choices_unit COMMAND nexus_sound_choices_tests)
set_tests_properties(sound_choices_unit PROPERTIES LABELS unit)

# The Linux UI output's stream (src/ui_audio_pcm.h): PulseAudio, else ALSA, over fake libraries that hear every sample.
add_executable(nexus_ui_audio_pcm_tests test_ui_audio_pcm.cpp)
target_compile_options(nexus_ui_audio_pcm_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_ui_audio_pcm_tests PRIVATE nexus_ui_audio_pcm)
add_test(NAME ui_audio_pcm_unit COMMAND nexus_ui_audio_pcm_tests)
set_tests_properties(ui_audio_pcm_unit PROPERTIES LABELS unit)

# The Android UI output's stream (src/ui_audio_aaudio.h): an AAudio playback stream of the system's sounds, over a fake
# AAudio that records what it is asked. Built and run in every tree, the Android one (through qemu) included.
add_executable(nexus_ui_audio_aaudio_tests test_ui_audio_aaudio.cpp)
target_compile_options(nexus_ui_audio_aaudio_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_ui_audio_aaudio_tests PRIVATE nexus_ui_audio_aaudio)
add_test(NAME ui_audio_aaudio_unit COMMAND nexus_ui_audio_aaudio_tests)
set_tests_properties(ui_audio_aaudio_unit PROPERTIES LABELS unit)

# The UI voice's output is playback only (src/ui_audio_output.h): no input surface in the sources that open it.
add_executable(nexus_ui_audio_output_tests test_ui_audio_output.cpp)
target_compile_options(nexus_ui_audio_output_tests PRIVATE ${NEXUS_WARNINGS})
target_include_directories(nexus_ui_audio_output_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(nexus_ui_audio_output_tests PRIVATE NEXUS_SRC_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME ui_audio_output_unit COMMAND nexus_ui_audio_output_tests)
set_tests_properties(ui_audio_output_unit PROPERTIES LABELS unit)

# The settings files' parsing (src/config.h), the window's and nexus-server's. Pure logic.
add_executable(nexus_config_tests test_config.cpp)
target_compile_options(nexus_config_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_config_tests PRIVATE nexus_config)
add_test(NAME config_unit COMMAND nexus_config_tests)
set_tests_properties(config_unit PROPERTIES LABELS unit)

# The sprint board's scrolling (src/scroll_glide.h): the curves, a tap against a hold, repeats, release, focus loss, the
# ends. Time is an argument.
add_executable(nexus_scroll_glide_tests test_scroll_glide.cpp)
target_compile_options(nexus_scroll_glide_tests PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_scroll_glide_tests PRIVATE nexus_scroll)
add_test(NAME scroll_glide_unit COMMAND nexus_scroll_glide_tests)
set_tests_properties(scroll_glide_unit PROPERTIES LABELS unit)

# The scanner's afterglow (src/scanner_glow.h): ui_style scanner_decay_seconds drives the glow, and a sweep drawn frame
# after frame never flickers. Time is an argument.
add_executable(nexus_scanner_glow_tests scanner_glow_test.cpp)
target_compile_options(nexus_scanner_glow_tests PRIVATE ${NEXUS_WARNINGS})
target_include_directories(nexus_scanner_glow_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME scanner_glow_unit COMMAND nexus_scanner_glow_tests)
set_tests_properties(scanner_glow_unit PROPERTIES LABELS unit)

# Per-bubble dashed outline geometry for the queued/held bubble (src/pending_dash.h). Pure math.
add_executable(nexus_pending_dash_tests test_pending_dash.cpp)
target_compile_options(nexus_pending_dash_tests PRIVATE ${NEXUS_WARNINGS})
target_include_directories(nexus_pending_dash_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME pending_dash_unit COMMAND nexus_pending_dash_tests)
set_tests_properties(pending_dash_unit PROPERTIES LABELS unit)

# One Command-V's two clipboard reads (src/paste_read.h): forms and text asked together on the press, joined in either
# order. Pure logic: no clipboard, no clock.
add_executable(nexus_paste_read_tests test_paste_read.cpp)
target_compile_options(nexus_paste_read_tests PRIVATE ${NEXUS_WARNINGS})
target_include_directories(nexus_paste_read_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME paste_read_unit COMMAND nexus_paste_read_tests)
set_tests_properties(paste_read_unit PROPERTIES LABELS unit)

# The tests that draw or set text: on when the window is built (NEXUS_WINDOW in CMakeLists.txt).
if(NEXUS_WINDOW)
    # The sprint tab's page (src/board.h) headless over Prax's HTML stack: a fixture board served from memory on Prax's null
    # network (no socket), QuickJS scripts and the system's fonts, with made-up clocks. A functional test, in a working
    # directory of its own.
    add_executable(nexus_board_tests test_board.cpp)
    target_compile_options(nexus_board_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_board_tests PRIVATE nexus_board nexus_view)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/board_work)
    add_test(NAME sprint_board COMMAND nexus_board_tests WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/board_work)
    set_tests_properties(sprint_board PROPERTIES LABELS functional TIMEOUT 60)

    # The window's input, headless: the view over a Prax UI context with no window and no GPU, fed key events. The clock is
    # made up, but text is set in the system's fonts, an outside service: so a functional test, not a unit test.
    # With --edges-shot FILE it draws one transcript to a PNG through the window's offscreen frame (src/offscreen.h).
    add_executable(nexus_input_tests test_input.cpp ${PROJECT_SOURCE_DIR}/src/offscreen.cpp)
    target_compile_options(nexus_input_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_input_tests PRIVATE nexus_frame prax::png prax::gpu_select prax::draw_select
        prax::image_select prax::compress_select)
    target_compile_definitions(nexus_input_tests PRIVATE
        NEXUS_USAGE_CARDS="${PROJECT_SOURCE_DIR}/tests/driver/usage_card_cases.json")
    # `nexus_input_queue_shot --take-queue-shot DIR`, where the server's supervisor is built, draws an empty Enter taking
    # the queue, through the window and the server's own state machine, before and after. A program of its own, run by
    # hand and by no test: linked into nexus_input_tests it made the window's tests build the server, so that a change
    # to a header both include rebuilt the server in ci.yml's linux-window job, past its 2 minutes (#832).
    if(TARGET nexus_supervisor)
        add_executable(nexus_input_queue_shot test_input.cpp ${PROJECT_SOURCE_DIR}/src/offscreen.cpp)
        target_compile_options(nexus_input_queue_shot PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_input_queue_shot PRIVATE nexus_frame prax::png prax::gpu_select prax::draw_select
            prax::image_select prax::compress_select nexus_supervisor)
        target_compile_definitions(nexus_input_queue_shot PRIVATE NEXUS_TAKE_QUEUE_SHOT
            NEXUS_USAGE_CARDS="${PROJECT_SOURCE_DIR}/tests/driver/usage_card_cases.json")
    endif()
    add_test(NAME window_application COMMAND ${CMAKE_COMMAND} "-DTOOL=${policy_tool}" "-DCHECK=$<TARGET_FILE:nexus_input_tests>"
        "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/window-application" "-DRULES=${PROJECT_SOURCE_DIR}/policy/rules"
        -P "${PROJECT_SOURCE_DIR}/tests/policy/window.cmake")
    set_tests_properties(window_application PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_group_drag COMMAND ${CMAKE_COMMAND} "-DTOOL=${policy_tool}" "-DCHECK=$<TARGET_FILE:nexus_input_tests>"
        "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/window-group-drag" "-DRULES=${PROJECT_SOURCE_DIR}/policy/rules"
        -P "${PROJECT_SOURCE_DIR}/tests/policy/group_drag.cmake")
    set_tests_properties(window_group_drag PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_group_close COMMAND ${CMAKE_COMMAND} "-DTOOL=${policy_tool}" "-DCHECK=$<TARGET_FILE:nexus_input_tests>"
        "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/window-group-close" "-DRULES=${PROJECT_SOURCE_DIR}/policy/rules"
        -P "${PROJECT_SOURCE_DIR}/tests/policy/group_close.cmake")
    set_tests_properties(window_group_close PROPERTIES LABELS functional TIMEOUT 30)
    # The window's input cases (test_input.cpp kInputCases): the fast ones in shards run side by side, each well inside a
    # pull request's 2 minutes (tier_pr, tests/tiers.txt), and the few over 5 s alone in window_input_slow (the nightly).
    # Together they are every case of the plain `nexus_input_tests` run, each once.
    set(window_input_shards 6)
    math(EXPR window_input_last "${window_input_shards} - 1")
    foreach(shard RANGE ${window_input_last})
        add_test(NAME window_input_shard_${shard} COMMAND nexus_input_tests --shard ${shard}/${window_input_shards})
        set_tests_properties(window_input_shard_${shard} PROPERTIES LABELS functional TIMEOUT 60)
    endforeach()
    add_test(NAME window_input_slow COMMAND nexus_input_tests --slow)
    # A heading sits close over what it heads in a reply and in the /info card, which is an aligned grid
    # (view.cpp spaceAbove, sessionInfo); it prints each gap, before and after 2026-12-03.
    add_test(NAME window_functional_markdown_spacing COMMAND nexus_input_tests --markdown-spacing)
    set_tests_properties(window_functional_markdown_spacing PROPERTIES LABELS functional TIMEOUT 60)
    add_test(NAME window_functional_reply_measure COMMAND nexus_input_tests --reply-measure)
    set_tests_properties(window_functional_reply_measure PROPERTIES LABELS functional TIMEOUT 60)
    # Sent bubbles of 2-4 lines use the narrowest width that keeps that line count.
    add_test(NAME window_functional_sent_balance COMMAND nexus_input_tests --balance)
    set_tests_properties(window_functional_sent_balance PROPERTIES LABELS functional TIMEOUT 60)
    # A closed AI reply paragraph never ends on one short word alone; the streaming one keeps the greedy wrap; each
    # break is shaped once (view.cpp orphanBreak).
    add_test(NAME window_functional_reply_orphans COMMAND nexus_input_tests --reply-orphans)
    set_tests_properties(window_functional_reply_orphans PROPERTIES LABELS functional TIMEOUT 60)
    # A long entry laid out by its pieces sets every word where the whole entry would (docs/frame-budget.md, "Long
    # entries").
    add_test(NAME window_functional_long_entries COMMAND nexus_input_tests --long-entries)
    set_tests_properties(window_functional_long_entries PROPERTIES LABELS functional TIMEOUT 60)
    add_test(NAME window_functional_notch COMMAND nexus_input_tests --notch)
    # One left edge for everything from the AI, one right edge for everything from the person (docs/policy.md).
    add_test(NAME window_functional_edges COMMAND nexus_input_tests --edges)
    # A long AI reply's first line sits on the bubble's content top.
    add_test(NAME window_functional_reply_band COMMAND nexus_input_tests --reply-band)
    set_tests_properties(window_functional_reply_band PROPERTIES LABELS functional TIMEOUT 30)
    set_tests_properties(window_functional_notch PROPERTIES LABELS functional TIMEOUT 30)
    set_tests_properties(window_functional_edges PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_header_line COMMAND nexus_input_tests --header-line)
    set_tests_properties(window_functional_header_line PROPERTIES LABELS functional TIMEOUT 30)
    # The state cursor: Lost is the hollow outline in idle's place, never the idle square, and no change of state flickers.
    add_test(NAME window_functional_cursor_states COMMAND nexus_input_tests --cursor-states)
    # A reply the server cut where a message was taken into the turn draws as one text: a link, a code span, bold or a
    # code block the cut fell inside draws whole, and a link completing late moves nothing.
    add_test(NAME window_functional_cut_replies COMMAND nexus_input_tests --cut-replies)
    set_tests_properties(window_functional_cut_replies PROPERTIES LABELS functional TIMEOUT 60)
    # The usage card, LOCKED (AGENTS.md "The usage card"): every card of tests/driver/usage_card_cases.json draws exactly
    # its lines, aligned left, with no title, and still across frames.
    add_test(NAME window_functional_usage_card_locked COMMAND nexus_input_tests --usage-card)
    set_tests_properties(window_functional_usage_card_locked PROPERTIES LABELS functional TIMEOUT 30)
    # Out of credits: one dark red bubble, in hide mode too, never stacked, gone when the credits are back.
    add_test(NAME window_functional_out_of_credits COMMAND nexus_input_tests --out-of-credits)
    set_tests_properties(window_functional_out_of_credits PROPERTIES LABELS functional TIMEOUT 30)
    # The profile's knobs (ui_text, ui_colors, ui_style, transcript_style.hidden_tool_prefixes) reach what the window
    # draws, and with none set it draws today's.
    add_test(NAME window_unit_profile_knobs COMMAND nexus_input_tests --profile-knobs)
    set_tests_properties(window_unit_profile_knobs PROPERTIES LABELS unit TIMEOUT 30)
    # A pasted image is its own rounded bubble, above the prompt and in a sent message: nothing painted behind it, the
    # prompt's left edge, one spacing around and between, no click that removes it, Command-Delete takes them all.
    # Issue #1098, on one paragraph-image-paragraph fixture: a double-click on a reply's image quotes the image itself,
    # Copy Image (the right press's menu, or a finger held 1 s) copies its original bytes with a bloop and a subtle
    # flash inside its frame alone, and a selection across it copies HTML and text in reading order; all still.
    add_test(NAME window_unit_image_quote_copy COMMAND nexus_input_tests --image-quote-copy)
    set_tests_properties(window_unit_image_quote_copy PROPERTIES LABELS unit TIMEOUT 30)
    add_test(NAME window_unit_image_bubbles COMMAND nexus_input_tests --image-bubbles)
    set_tests_properties(window_unit_image_bubbles PROPERTIES LABELS unit TIMEOUT 30)
    set_tests_properties(window_functional_cursor_states PROPERTIES LABELS functional TIMEOUT 30)
    # The glow round the cursors and the scanner's lamps: scaled by each lamp's light, drawn, moving nothing, every
    # setting read.
    add_test(NAME window_functional_glow COMMAND nexus_input_tests --glow)
    set_tests_properties(window_functional_glow PROPERTIES LABELS functional TIMEOUT 30)
    # Session isolation: an error shows on the tab of the session it was written for, never on the tab that shows.
    add_test(NAME window_functional_problem_tab COMMAND nexus_input_tests --problem-tab)
    set_tests_properties(window_functional_problem_tab PROPERTIES LABELS functional TIMEOUT 30)
    # Compact work groups: the latest three lines, a double-click that quotes every line and draws no popup, and a
    # double-click on every kind of block.
    # Peer talk (docs/peer-talk.md): in stock hide mode ("show") the AI's prose shows while incoming bus messages and
    # tool lines hide; under "fold" it shows nothing (no line, no count, no space) except an ending question.
    add_test(NAME window_functional_peer_talk COMMAND nexus_input_tests --peer)
    set_tests_properties(window_functional_peer_talk PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_work_groups COMMAND nexus_input_tests --work)
    set_tests_properties(window_functional_work_groups PROPERTIES LABELS functional TIMEOUT 30)
    # The prompt's quotes rendered: a bar and muted lines for the Markdown quote, one unit to Backspace, Delete, the
    # arrows and a selection, the same bytes sent, several in the order added (Glenn, 2026-11-30).
    add_test(NAME window_functional_prompt_quotes COMMAND nexus_input_tests --prompt-quotes)
    set_tests_properties(window_functional_prompt_quotes PROPERTIES LABELS functional TIMEOUT 30)
    # The person's own text is the regular weight in the prompt and in the sent bubble. Markdown strong stays bold.
    # A quote stays the regular weight.
    add_test(NAME window_functional_sent_weight COMMAND nexus_input_tests --sent-weight)
    set_tests_properties(window_functional_sent_weight PROPERTIES LABELS functional TIMEOUT 30)
    # Headless, offscreen at 2x: a person's message quoting an AI's line with the reply under it, a quote alone, and the
    # prompt holding the same line quoted by a double-click with a word typed under it: one quote gap under each quote
    # (Glenn, 2026-12-01: "This is too much vertical space").
    add_test(NAME window_quote_gap_screenshot COMMAND nexus_input_tests --quote-gap-shot ${CMAKE_CURRENT_BINARY_DIR}/quote_gap.png)
    set_tests_properties(window_quote_gap_screenshot PROPERTIES LABELS functional TIMEOUT 30)
    # Markdown renders in the prompt as it is typed, as the sent bubble draws it (Glenn, 2026-12-01: "the idea is that
    # markdown renders as it's typed"): emphasis italic at the prompt's regular weight, strong, inline code, its markers dimmed;
    # no jump, the caret and the selection exact. The shot draws his sentence in the bubble and the prompt.
    add_test(NAME window_functional_prompt_markdown COMMAND nexus_input_tests --prompt-markdown)
    set_tests_properties(window_functional_prompt_markdown PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_prompt_markdown_shot COMMAND nexus_input_tests --prompt-markdown-shot
        ${CMAKE_CURRENT_BINARY_DIR}/prompt_markdown.png)
    set_tests_properties(window_functional_prompt_markdown_shot PROPERTIES LABELS functional TIMEOUT 30)
    # No AIs: the notice alone, in the whole window's middle (#212).
    add_test(NAME window_functional_no_ais COMMAND nexus_input_tests --no-ais)
    set_tests_properties(window_functional_no_ais PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_compact_header COMMAND nexus_input_tests --compact-header)
    set_tests_properties(window_functional_compact_header PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_system_clock COMMAND nexus_input_tests --system-clock)
    set_tests_properties(window_functional_system_clock PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_ui_config COMMAND ${CMAKE_COMMAND} "-DTOOL=${policy_tool}" "-DCHECK=$<TARGET_FILE:nexus_input_tests>"
        "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/ui-config-test" "-DRULES=${PROJECT_SOURCE_DIR}/policy/rules"
        -P "${PROJECT_SOURCE_DIR}/tests/policy/ui_config.cmake")
    set_tests_properties(window_functional_ui_config PROPERTIES LABELS functional TIMEOUT 30)
    # Input shows on the press (Glenn, 2026-12-02: "everything driven by the user from input, must have immediate
    # change"): /goal's bubble, blip and overlay, one copy sound, no blip for a refused send, busy at once; and no grey
    # ahead of the server on a stop (models/PressedLook.tla).
    add_test(NAME window_functional_immediate_feedback COMMAND nexus_input_tests --immediate)
    set_tests_properties(window_functional_immediate_feedback PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_goal COMMAND nexus_input_tests --goal)
    set_tests_properties(window_functional_goal PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_clean_notices COMMAND nexus_input_tests --clean-notices)
    set_tests_properties(window_functional_clean_notices PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME window_functional_prompt_follow COMMAND nexus_input_tests --prompt-follow)
    set_tests_properties(window_functional_prompt_follow PROPERTIES LABELS functional TIMEOUT 30)
    set_tests_properties(window_input_slow PROPERTIES LABELS functional TIMEOUT 60)

    # Undo close's rekey on the real desktop terminals (test_terminal_rekey.cpp): every map keyed by the tab's id moves,
    # the start thread's too. No shell starts; a probe fills the maps. No clock, no socket.
    add_executable(nexus_terminal_rekey_tests test_terminal_rekey.cpp)
    target_compile_options(nexus_terminal_rekey_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_terminal_rekey_tests PRIVATE nexus_terminals)
    add_test(NAME terminal_rekey_unit COMMAND nexus_terminal_rekey_tests)
    set_tests_properties(terminal_rekey_unit PROPERTIES LABELS unit TIMEOUT 30)

    # A terminal tab with a real shell on a pseudoterminal: a functional test (a process, real time). Its working directory
    # is its own, under the build tree.
    # A stand-in ssh, named ssh in a directory of its own, connects nowhere (fake_ssh.cpp): the test puts it first on the
    # PATH.
    add_executable(nexus_fake_ssh fake_ssh.cpp)
    target_compile_options(nexus_fake_ssh PRIVATE ${NEXUS_WARNINGS})
    set_target_properties(nexus_fake_ssh PROPERTIES OUTPUT_NAME ssh RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fake_ssh)
    add_executable(nexus_terminal_tests test_terminal.cpp)
    target_compile_options(nexus_terminal_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_terminal_tests PRIVATE nexus_terminals)
    add_dependencies(nexus_terminal_tests nexus_fake_ssh)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/terminal_work)
    add_test(NAME window_terminal COMMAND nexus_terminal_tests $<TARGET_FILE_DIR:nexus_fake_ssh>
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/terminal_work)
    set_tests_properties(window_terminal PROPERTIES LABELS functional TIMEOUT 60)

    # The window's frame code around the AI tabs (test_frame_host.cpp): FrameHost over a fake link, no window.
    add_executable(nexus_frame_host_tests test_frame_host.cpp)
    target_compile_options(nexus_frame_host_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_frame_host_tests PRIVATE nexus_frame)
    add_test(NAME frame_host_unit COMMAND nexus_frame_host_tests)
    set_tests_properties(frame_host_unit PROPERTIES LABELS unit TIMEOUT 30)

    # What every window keeps in its client home (test_client_home_keep.cpp, src/client_home_keep.h): each kept item
    # round-trips through the frame host on the desktop's kind of window and the phone's, and no entry point (main.cpp,
    # main_ios.cpp, main_android.cpp) opens, reads or wires a kept file itself. Its homes are in its working directory.
    add_executable(nexus_client_home_keep_tests test_client_home_keep.cpp)
    target_compile_options(nexus_client_home_keep_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_client_home_keep_tests PRIVATE nexus_frame)
    target_compile_definitions(nexus_client_home_keep_tests PRIVATE NEXUS_SRC_ROOT="${PROJECT_SOURCE_DIR}")
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/client_home_keep)
    add_test(NAME client_home_keep_unit COMMAND nexus_client_home_keep_tests
        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/client_home_keep)
    set_tests_properties(client_home_keep_unit PROPERTIES LABELS unit TIMEOUT 30)

    # The UI voice's cues (test_ui_audio_cue.cpp): the shipped nudge a little louder than the send blip, one-note cues as
    # before, notes stepping cleanly. Rendered in memory, as the voice plays them: no device, no clock.
    add_executable(nexus_ui_audio_cue_tests test_ui_audio_cue.cpp)
    target_compile_options(nexus_ui_audio_cue_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ui_audio_cue_tests PRIVATE nexus_view nexus_ui_audio_cue)
    target_compile_definitions(nexus_ui_audio_cue_tests PRIVATE NEXUS_SRC_ROOT="${PROJECT_SOURCE_DIR}")
    add_test(NAME ui_audio_cue_unit COMMAND nexus_ui_audio_cue_tests)
    set_tests_properties(ui_audio_cue_unit PROPERTIES LABELS unit TIMEOUT 30)

    # The first switch from the Dashboard to an AI's tab as the iOS window draws it, above an on-screen keyboard whose
    # rect comes on time, early, late, with a gap or never (test_keyboard_frames.cpp): the focus and the keyboard settle
    # once and no frame asks for another. A kit with no window, the system's fonts, made-up time.
    add_executable(nexus_keyboard_frames_tests test_keyboard_frames.cpp)
    target_compile_options(nexus_keyboard_frames_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_keyboard_frames_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_keyboard_frames_tests PRIVATE nexus_frame)
    add_test(NAME keyboard_frames_unit COMMAND nexus_keyboard_frames_tests)
    set_tests_properties(keyboard_frames_unit PROPERTIES LABELS unit TIMEOUT 30)
    # A terminal tab whose shell runs on the server, shown frame after frame with no input as the iOS window shows it
    # (test_terminal_frames.cpp): the focus, the keyboard and the title stay put. A kit with no window, the system's
    # fonts, made-up time.
    add_executable(nexus_terminal_frames_tests test_terminal_frames.cpp ${PROJECT_SOURCE_DIR}/src/remote_terminals.cpp)
    target_compile_options(nexus_terminal_frames_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_terminal_frames_tests PRIVATE nexus_frame prax::studio_terminal prax::vterm)
    add_test(NAME terminal_frames_unit COMMAND nexus_terminal_frames_tests)
    set_tests_properties(terminal_frames_unit PROPERTIES LABELS unit TIMEOUT 30)

    # Switching an AI's account (src/account_menu.h): the touch screen's menu under the AI's tab, the signed-in accounts dialog, /account
    # and /logout commands, and no account menu from a desktop's double-click on the tab, over the real frame code, a kit with no window and a fake link. The system's
    # fonts, made-up time.
    add_executable(nexus_account_menu_tests test_account_menu.cpp)
    target_compile_options(nexus_account_menu_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_account_menu_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_account_menu_tests PRIVATE nexus_frame)
    add_test(NAME account_menu_unit COMMAND nexus_account_menu_tests)
    set_tests_properties(account_menu_unit PROPERTIES LABELS unit TIMEOUT 30)

    # The "Disconnected" card (src/sync/disconnected.h, drawn by view.cpp): over the dashboard and AI tabs a second
    # after the server is lost, never over a terminal, still while the loss lasts, gone when the link is heard again;
    # over the real frame code, a kit with no window and a fake link. The system's fonts, made-up time.
    add_executable(nexus_disconnected_tests test_disconnected.cpp)
    target_compile_options(nexus_disconnected_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_disconnected_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_disconnected_tests PRIVATE nexus_frame)
    add_test(NAME disconnected_unit COMMAND nexus_disconnected_tests)
    set_tests_properties(disconnected_unit PROPERTIES LABELS unit TIMEOUT 30)
    # The menu of an AI's live sessions under its tab (view.cpp sessionDropMenu, routeSessionMenu; sync/tab_sessions.h),
    # the tab's text (the AI's name alone, whatever its sessions), Command-N, and the menu Command-Up/Down open. With
    # --step-shot FILE it draws three sessions after Command-Down to a PNG through the offscreen frame (src/offscreen.h).
    add_executable(nexus_session_menu_tests test_session_menu.cpp ${PROJECT_SOURCE_DIR}/src/offscreen.cpp)
    target_compile_options(nexus_session_menu_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_session_menu_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_session_menu_tests PRIVATE nexus_frame prax::png prax::gpu_select prax::draw_select
        prax::image_select prax::compress_select)
    add_test(NAME session_menu_unit COMMAND nexus_session_menu_tests)
    set_tests_properties(session_menu_unit PROPERTIES LABELS unit TIMEOUT 30)
    # The prompt's history (src/prompt_history.h, view.cpp routePromptHistory): Up and Down in an empty AI prompt
    # through what the person sent in the session the tab shows, through the real FrameHost and View. Made-up time.
    add_executable(nexus_prompt_history_tests test_prompt_history.cpp)
    target_compile_options(nexus_prompt_history_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_prompt_history_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_prompt_history_tests PRIVATE nexus_frame)
    add_test(NAME prompt_history_unit COMMAND nexus_prompt_history_tests)
    set_tests_properties(prompt_history_unit PROPERTIES LABELS unit TIMEOUT 30)

    # The help sheet (/help; src/help_sheet.h, drawn by view.cpp, its input taken by FrameHost through helpInput):
    # opened and closed by its keys with the draft untouched, modal, still across open, held and close, scrolled by
    # keys and pixels, laid out again on a resize with nothing clipped; planHelp's breakpoints; every binding on the
    # sheet and in a group; a rebound key and a regrouped sheet from the person's layer. Made-up time.
    add_executable(nexus_help_overlay_tests test_help_overlay.cpp)
    target_compile_options(nexus_help_overlay_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_help_overlay_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_help_overlay_tests PRIVATE nexus_frame)
    target_compile_definitions(nexus_help_overlay_tests PRIVATE NEXUS_TEST_VERSION="${PROJECT_VERSION}")
    add_test(NAME help_overlay_unit COMMAND nexus_help_overlay_tests)
    set_tests_properties(help_overlay_unit PROPERTIES LABELS unit TIMEOUT 30)

    # Where every popup stands (view.cpp popupLayer, Prax's centred dialogs): each kind's card at the window's middle,
    # across and down, at three window sizes, the transcript scrolled; over the real frame code as the desktop app
    # builds it, a kit with no window and a fake link. The system's fonts, made-up time.
    # The policy's modals as the window reads them (window_app.h readModals): what it cannot draw is refused.
    add_executable(nexus_modals_policy_tests modals_policy_test.cpp)
    target_compile_options(nexus_modals_policy_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_modals_policy_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_modals_policy_tests PRIVATE nexus_frame)
    add_test(NAME modals_policy_unit COMMAND nexus_modals_policy_tests)
    set_tests_properties(modals_policy_unit PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(nexus_popups_tests test_popups.cpp)
    target_compile_options(nexus_popups_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_popups_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_popups_tests PRIVATE nexus_frame)
    add_test(NAME popups_unit COMMAND nexus_popups_tests)
    set_tests_properties(popups_unit PROPERTIES LABELS unit TIMEOUT 30)
    # `nexus_popups_shot DIR` draws every dialog to a PNG (offscreen.h), to look at: run by hand and by no test.
    add_executable(nexus_popups_shot EXCLUDE_FROM_ALL test_popups.cpp ${PROJECT_SOURCE_DIR}/src/offscreen.cpp)
    target_compile_options(nexus_popups_shot PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_popups_shot PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_popups_shot PRIVATE nexus_frame prax::png prax::gpu_select prax::draw_select
        prax::image_select prax::compress_select)
    target_compile_definitions(nexus_popups_shot PRIVATE NEXUS_POPUPS_SHOT)

    # Escape out of every modal (view.h kModalKinds, dismissModal): it closes, and plays sounds.cancel once, on the key
    # event. Over the real frame code as the desktop app builds it, a kit with no window and a fake link; made-up time.
    add_executable(nexus_modal_escape_tests test_modal_escape.cpp)
    target_compile_options(nexus_modal_escape_tests PRIVATE ${NEXUS_WARNINGS})
    target_include_directories(nexus_modal_escape_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(nexus_modal_escape_tests PRIVATE nexus_frame)
    add_test(NAME modal_escape_unit COMMAND nexus_modal_escape_tests)
    set_tests_properties(modal_escape_unit PROPERTIES LABELS unit TIMEOUT 30)

    if(NEXUS_SERVER_PARTS)
        add_executable(account_picker_trace account_picker_trace.cpp)
        target_compile_options(account_picker_trace PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(account_picker_trace PRIVATE nexus_frame)
        add_dependencies(model_checks account_picker_trace)
        tlc_test(tlc_window_account_picker_trace AccountPickerTrace AccountPickerTrace.cfg pass PICKERTRACE)
        tlc_test(tlc_window_account_picker_trace_cancel_rejected AccountPickerTrace AccountPickerTrace.cfg
            invariant PROPERTY Matches PICKERTRACE FAULTY cancel)
        # The window's account state for a conversation (models/WindowLogin.tla): FrameHost walked over a fake server
        # and link, each trace a behaviour of the spec.
        add_executable(window_login_walk window_login_walk.cpp)
        target_compile_options(window_login_walk PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(window_login_walk PRIVATE nexus_frame)
        add_dependencies(model_checks window_login_walk)
        foreach(seed 1 2 3)
            tlc_test(tlc_window_login_trace_seed_${seed} WindowLoginTrace WindowLoginTrace.cfg pass
                     SIMPLEWALK window_login_walk DATA WindowLoginTraceData SEED ${seed} STEPS 400)
        endforeach()
        # Repeat the model-only walk over the actual window lock, view and event gate. This target needs
        # nexus_frame, so only the nightly model-window job runs it, alongside window_login_walk.
        add_executable(window_lock_walk ../model/lock_walk.cpp)
        target_compile_definitions(window_lock_walk PRIVATE NEXUS_WINDOW_LOCK_WALK=1)
        target_compile_options(window_lock_walk PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(window_lock_walk PRIVATE nexus_frame)
        add_dependencies(model_checks window_lock_walk)
        foreach(seed 1 2 3)
            tlc_test(tlc_window_lock_trace_seed_${seed} ClientLockTrace ClientLockTrace.cfg pass
                     SIMPLEWALK window_lock_walk DATA ClientLockTraceData SEED ${seed} STEPS 1000)
        endforeach()
        foreach(fault draw input)
            tlc_test(tlc_window_lock_trace_faulty_${fault}_rejected ClientLockTrace ClientLockTrace.cfg invariant
                     PROPERTY TraceMatches SIMPLEWALK window_lock_walk DATA ClientLockTraceData SEED 1 STEPS 1000 FAULTY ${fault})
        endforeach()
        # Only this synthetic walk links the extra translation unit. It resolves FrameHost
        # before the normal static archive, whose own object stays intact. The copy requires
        # a symbol supplied only by this test and omits the gate only for its marked burst.
        set(host_source "${PROJECT_SOURCE_DIR}/src/frame_host.cpp")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${host_source}")
        file(READ "${host_source}" host_original)
        set(gate "if (view->lockScreen && isInputEvent(e)) return !lockScreenTakes(e);")
        string(FIND "${host_original}" "${gate}" first_gate)
        string(FIND "${host_original}" "${gate}" last_gate REVERSE)
        if(first_gate LESS 0 OR NOT first_gate EQUAL last_gate)
            message(FATAL_ERROR "Expected one FrameHost input gate for the window lock trace control")
        endif()
        string(REPLACE "${gate}" "if (&e != ::lockWalkSample) { ${gate} }" host_control "${host_original}")
        set(host_copy "${CMAKE_CURRENT_BINARY_DIR}/frame_host_lock_control.cpp")
        file(CONFIGURE OUTPUT "${host_copy}" CONTENT
            "#ifndef NEXUS_LOCK_GATE_CONTROL\n#error Test fixture only\n#endif\nextern const void* lockWalkSample;\n${host_control}" @ONLY)
        add_executable(window_lock_gate_control EXCLUDE_FROM_ALL ../model/lock_walk.cpp "${host_copy}")
        target_compile_definitions(window_lock_gate_control PRIVATE NEXUS_WINDOW_LOCK_WALK=1 NEXUS_LOCK_GATE_CONTROL=1)
        target_compile_options(window_lock_gate_control PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(window_lock_gate_control PRIVATE nexus_frame)
        add_dependencies(model_checks window_lock_gate_control)
        tlc_test(tlc_window_lock_trace_missing_gate_rejected ClientLockTrace ClientLockTrace.cfg invariant
                 PROPERTY TraceMatches SIMPLEWALK window_lock_gate_control DATA ClientLockTraceData SEED 1 STEPS 1000)
        # What a press shows ahead of the server (models/PressedLook.tla): FrameHost's sent-prompt look and pressed goal
        # walked over a fake server and link, each trace a behaviour of the spec; the walk of the first version of PR 721
        # (a stop shown idle from the press: grey ahead of the server) rejected. Command-N is walked too: its page shows
        # the AI at work until its create is answered.
        add_executable(pressed_look_walk pressed_look_walk.cpp)
        target_compile_options(pressed_look_walk PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(pressed_look_walk PRIVATE nexus_frame)
        add_dependencies(model_checks pressed_look_walk)
        foreach(seed 1 2 3 4)
            tlc_test(tlc_pressed_look_trace_seed_${seed} PressedLookTrace PressedLookTrace.cfg pass
                     SIMPLEWALK pressed_look_walk DATA PressedLookTraceData SEED ${seed} STEPS 300)
        endforeach()
        tlc_test(tlc_pressed_look_trace_faulty_stop_grey_rejected PressedLookTrace PressedLookTrace.cfg deadlock
                 SIMPLEWALK pressed_look_walk DATA PressedLookTraceData SEED 1 STEPS 300 FAULTY stop-grey)
    endif()

    # The frame budget (test_frames.cpp): the window's real frame code (src/frame_host.h) driven against slow fakes, each
    # frame's main-thread work measured by the hitch detector on the real clock against 8.3 ms (120 Hz). Real shells,
    # real time and the system's fonts: a functional test, in a working directory of its own. slow_ssh stands in for an
    # ssh whose host never answers.
    if(NEXUS_LINK)
        add_executable(nexus_slow_ssh slow_ssh.cpp)
        target_compile_options(nexus_slow_ssh PRIVATE ${NEXUS_WARNINGS})
        add_executable(nexus_frame_tests test_frames.cpp)
        target_compile_options(nexus_frame_tests PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_frame_tests PRIVATE nexus_frame nexus_link prax::png prax::gpu prax::compress_select)
        add_dependencies(nexus_frame_tests nexus_slow_ssh)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/frame_work)
        add_test(NAME window_frame_budget COMMAND nexus_frame_tests $<TARGET_FILE:nexus_slow_ssh>
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/frame_work)
        set_tests_properties(window_frame_budget PROPERTIES LABELS functional TIMEOUT 90)
        # The proof that a real hitch fails every run: 10 ms of busy work on one frame, in a case whose frame count is
        # fixed (matched by frame number) and in one that waits on real time (matched by its place among the events).
        add_test(NAME window_frame_budget_injected COMMAND nexus_frame_tests $<TARGET_FILE:nexus_slow_ssh>
            --inject typing_over_a_long_history 100 typing_over_a_long_history
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/frame_work)
        set_tests_properties(window_frame_budget_injected PROPERTIES LABELS functional TIMEOUT 60
            PASS_REGULAR_EXPRESSION "HITCH in every run: frame 100, phase keep")
        add_test(NAME window_frame_budget_injected_paced COMMAND nexus_frame_tests $<TARGET_FILE:nexus_slow_ssh>
            --inject text_scale 20 text_scale
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/frame_work)
        set_tests_properties(window_frame_budget_injected_paced PROPERTIES LABELS functional TIMEOUT 60
            PASS_REGULAR_EXPRESSION "HITCH in every run: frame 20, phase keep")
    endif()

    # The window's side of in-app sign-in (src/frame_host.h LinkSignIn) over a recording port: the claim once shown, the
    # open with no gate on one machine and with one across two, nothing for a flow another window holds. The browser and
    # the gate are the test's seams (no URL opened, no socket): unit.
    add_executable(nexus_signin_host_tests test_signin_host.cpp)
    target_compile_options(nexus_signin_host_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_signin_host_tests PRIVATE nexus_frame)
    add_test(NAME window_unit_signin COMMAND nexus_signin_host_tests)
    set_tests_properties(window_unit_signin PROPERTIES LABELS unit TIMEOUT 30)

    # The window's side of the client lock (src/window_lock.h) over recording hooks and a fake authenticator: what
    # locking, unlocking, asking and input do to the window, the idle timeout's limits, no sound while locked. Unit.
    add_executable(nexus_window_lock_tests test_window_lock.cpp)
    target_compile_options(nexus_window_lock_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_window_lock_tests PRIVATE nexus_frame)
    if(TARGET window_lock_walk)
        # Compile the walk with the PR window tier. TLC stays in model-window overnight.
        add_dependencies(nexus_window_lock_tests window_lock_walk)
    endif()
    add_test(NAME window_lock_unit COMMAND nexus_window_lock_tests)
    set_tests_properties(window_lock_unit PROPERTIES LABELS unit TIMEOUT 30)

    # The link opener (src/url_opener.h) over a stub browser: in order off the caller's thread, and a stuck browser call
    # that keeps closing waiting 2 s at most. Real threads and time: functional.
    add_executable(nexus_url_opener_tests test_url_opener.cpp)
    target_compile_options(nexus_url_opener_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_url_opener_tests PRIVATE nexus_frame)
    # Its end over a test clock and stub handlers (no real time, no process): joined when done, a stuck call left after
    # the bound with nothing of the window's to borrow, a stuck handler left, and closing during a handler's wait.
    set(url_opener_unit_cases done running borrow handed)
    if(UNIX AND NOT APPLE)
        list(APPEND url_opener_unit_cases handler stuckchild closing)
    endif()
    if(WIN32)
        list(APPEND url_opener_unit_cases windows)
    endif()
    foreach(case IN LISTS url_opener_unit_cases)
        add_test(NAME window_url_opener_${case}_unit COMMAND nexus_url_opener_tests ${case})
        set_tests_properties(window_url_opener_${case}_unit PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
    foreach(case ordered stuck)
        add_test(NAME window_functional_url_opener_${case} COMMAND nexus_url_opener_tests ${case})
        set_tests_properties(window_functional_url_opener_${case} PROPERTIES LABELS functional TIMEOUT 30)
    endforeach()
    # Linux: the window runs xdg-open itself (url_opener.h runOpener): its exit says whether a browser took the link,
    # and nothing a handler prints reaches the window's stderr. Real processes and time: functional.
    if(UNIX AND NOT APPLE)
        add_test(NAME window_functional_url_opener_opener COMMAND nexus_url_opener_tests opener
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(window_functional_url_opener_opener PROPERTIES LABELS functional TIMEOUT 30)
    endif()

    # `nexus --state` against a fixture state (fixtures/busy.state, written by tests/server's ais_functional_window
    # from the fake driver), with HOME an empty directory: it draws from the file alone (state_screenshot.cmake).
    if(NEXUS_LINK AND TARGET nexus)
        add_test(NAME window_state_screenshot COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
            -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/busy.state -DWORK=${CMAKE_CURRENT_BINARY_DIR}/state_screenshot
            -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
        set_tests_properties(window_state_screenshot PROPERTIES LABELS functional TIMEOUT 60)
        # The same with the help sheet open over the page, scrolled partway, at a size of its own (--help-sheet).
        add_test(NAME window_help_screenshot COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
            -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/busy.state -DWORK=${CMAKE_CURRENT_BINARY_DIR}/help_screenshot
            "-DEXTRA=--help-sheet;--help-scroll;300;--size;1280x800" -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
        set_tests_properties(window_help_screenshot PROPERTIES LABELS functional TIMEOUT 60)
        # The sign-in code's ask card over the page as it opens (--ask-code): one centred line, one empty pill.
        add_test(NAME window_ask_screenshot COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
            -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/busy.state -DWORK=${CMAKE_CURRENT_BINARY_DIR}/ask_screenshot
            "-DEXTRA=--ask-code;--size;1600x1000" -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
        set_tests_properties(window_ask_screenshot PROPERTIES LABELS functional TIMEOUT 60)
        # An AI with four live sessions (fixtures/sessions.state: busy.state's session and three more of its AI, at
        # work, stopped and down): its tab shows the AI's name alone; with --session-menu, one click on the tab has
        # opened the menu of them under it, newest first, each with its light.
        add_test(NAME window_sessions_screenshot COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
            -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sessions.state -DWORK=${CMAKE_CURRENT_BINARY_DIR}/sessions_screenshot
            "-DEXTRA=--size;1600x1000" -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
        set_tests_properties(window_sessions_screenshot PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME window_session_menu_screenshot COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
            -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sessions.state
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/session_menu_screenshot
            "-DEXTRA=--size;1600x1000;--session-menu" -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
        set_tests_properties(window_session_menu_screenshot PROPERTIES LABELS functional TIMEOUT 60)
        # Command-W's modal (--archive-ask, view.cpp modalCard, window.star _modals archive_session): "Archive
        # session?", yes and no, a rounded card centred over the dimmed window with the modal outline.
        add_test(NAME window_archive_screenshot COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
            -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sessions.state
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/archive_screenshot
            "-DEXTRA=--size;1600x1000;--archive-ask" -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
        set_tests_properties(window_archive_screenshot PROPERTIES LABELS functional TIMEOUT 60)
        # A person's message holding a pasted image followed by text (--demo-image, fixtures/benchmarks.png, 1600 x 900):
        # the image its own rounded bubble, one footer_padding above the text's bubble.
        add_test(NAME window_image_bubble_screenshot COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
            -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/busy.state -DWORK=${CMAKE_CURRENT_BINARY_DIR}/image_bubble_screenshot
            "-DEXTRA=--demo-image;${CMAKE_CURRENT_SOURCE_DIR}/fixtures/benchmarks.png;--size;1280x1200"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
        set_tests_properties(window_image_bubble_screenshot PROPERTIES LABELS functional TIMEOUT 60)
        # Two pasted images waiting above the prompt (--demo-pending), each its own rounded bubble on the prompt's left
        # edge, footer_padding from the output card, the prompt and each other, under a held message (--demo-held).
        add_test(NAME window_pending_images_screenshot COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
            -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/busy.state -DWORK=${CMAKE_CURRENT_BINARY_DIR}/pending_images_screenshot
            "-DEXTRA=--demo-pending;${CMAKE_CURRENT_SOURCE_DIR}/fixtures/benchmarks.png;--demo-pending;${CMAKE_CURRENT_SOURCE_DIR}/fixtures/benchmarks.png;--demo-held;After that, look at the queue;--size;1280x900"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
        set_tests_properties(window_pending_images_screenshot PROPERTIES LABELS functional TIMEOUT 60)
        # The help sheet with its banner at its top, at a laptop's, a MacBook's and a large display's sizes, a narrow
        # window (cropped from the right), a very narrow one and a short one (capped at a fifth of the height).
        foreach(size 1280x800 1728x1117 2560x1440 860x1117 480x900 1728x600)
            add_test(NAME window_help_banner_${size} COMMAND ${CMAKE_COMMAND} -DNEXUS=$<TARGET_FILE:nexus>
                -DSTATE=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/busy.state
                -DWORK=${CMAKE_CURRENT_BINARY_DIR}/help_banner_${size} "-DEXTRA=--help-sheet;--size;${size}"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/state_screenshot.cmake)
            set_tests_properties(window_help_banner_${size} PROPERTIES LABELS functional TIMEOUT 60)
        endforeach()
    endif()

    # /restart's handshake with the real, built window, in a home of its own under the build directory
    # (restart_functional.cpp): it waits for the lock, reads restart.txt, opens and says it is up. It opens a real
    # window, so it runs only where display_guard.h allows (the nightly's Mac).
    if(APPLE AND TARGET nexus)
        add_executable(nexus_restart_functional restart_functional.cpp)
        target_compile_options(nexus_restart_functional PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(nexus_restart_functional PRIVATE nexus_window_logic)
        add_dependencies(nexus_restart_functional nexus)
        add_test(NAME window_functional_restart COMMAND nexus_restart_functional $<TARGET_FILE:nexus>
            ${CMAKE_CURRENT_BINARY_DIR}/restart_functional)
        set_tests_properties(window_functional_restart PROPERTIES LABELS functional TIMEOUT 60)
        add_test(NAME window_unit_display_refused_restart COMMAND ${CMAKE_COMMAND}
            "-DPROGRAMS=$<TARGET_FILE:nexus_restart_functional>|$<TARGET_FILE:nexus>|${CMAKE_CURRENT_BINARY_DIR}/restart_refused"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/display_refused.cmake)
        set_tests_properties(window_unit_display_refused_restart PROPERTIES LABELS unit)
    endif()

    # On Windows --server-command goes to the WSL2 relay as `-- COMMAND` (since d6b5c093; relay_words.h
    # relayWithServerCommand, its cases in tests/relay/relay_test.cpp). The window reads it on that path: an empty one is
    # refused there, before the relay starts and before any window opens. Until 2026-12-03 this test asked for the old
    # refusal of every server command on Windows, which d6b5c093 removed, and timed out with the window running.
    if(WIN32 AND TARGET nexus)
        add_test(NAME window_server_command_empty COMMAND nexus --server localhost --server-command " ")
        set_tests_properties(window_server_command_empty PROPERTIES LABELS functional TIMEOUT 30
            PASS_REGULAR_EXPRESSION "--server-command: the server command is empty")
    endif()
endif()

if(NEXUS_WINDOW AND APPLE)
    add_executable(nexus_platform_priority_tests test_platform_priority.mm ../../src/platform_mac.mm)
    target_compile_options(nexus_platform_priority_tests PRIVATE ${NEXUS_WARNINGS} -fobjc-arc)
    target_link_libraries(nexus_platform_priority_tests PRIVATE prax::surface nexus_model "-framework AppKit" "-framework CoreGraphics"
        "-framework UserNotifications")
    add_test(NAME window_functional_foreground_priority COMMAND nexus_platform_priority_tests)
    set_tests_properties(window_functional_foreground_priority PROPERTIES LABELS functional TIMEOUT 15)

    # Issue #1098 on the real clipboard: Copy Image and a selection across an image written by clip_write.h and read
    # back by another process (osascript) as another app pastes: the original PNG byte for byte, its full-size pixels,
    # the HTML in reading order, the words in place. It saves the person's clipboard first and puts it back.
    add_executable(nexus_clipboard_roundtrip clipboard_roundtrip_mac.mm)
    target_compile_options(nexus_clipboard_roundtrip PRIVATE ${NEXUS_WARNINGS} -fobjc-arc)
    target_link_libraries(nexus_clipboard_roundtrip PRIVATE nexus_view prax::app_select prax::png "-framework AppKit")
    add_test(NAME window_functional_clipboard_roundtrip COMMAND nexus_clipboard_roundtrip)
    set_tests_properties(window_functional_clipboard_roundtrip PROPERTIES LABELS functional TIMEOUT 30)

    # The system hotkey's zoom and fade measured on the window server (src/toggle_motion.h, platform.h scaleOverlay):
    # frames between hidden and whole, rising and ending exactly whole, nexus's own frame on each, a hide that leaves
    # nothing behind, and nothing else animated (Glenn, 2026-12-04: "get it back, and lock that in.").
    add_executable(nexus_toggle_zoom_tests toggle_zoom_test.mm ../../src/platform_mac.mm)
    target_compile_options(nexus_toggle_zoom_tests PRIVATE ${NEXUS_WARNINGS} -fobjc-arc)
    target_link_libraries(nexus_toggle_zoom_tests PRIVATE prax::surface nexus_model "-framework AppKit"
        "-framework CoreGraphics" "-framework QuartzCore" "-framework UserNotifications")
    add_test(NAME window_functional_toggle_zoom COMMAND nexus_toggle_zoom_tests)
    set_tests_properties(window_functional_toggle_zoom PROPERTIES LABELS functional TIMEOUT 20)

    # Launch shows nothing: the real nexus started as its login item starts it, watched on the window server
    # (launch_watch.mm), its fixture profile binding the overlay to a key nobody presses and silencing its start.
    add_executable(nexus_launch_watch launch_watch.mm)
    target_compile_options(nexus_launch_watch PRIVATE ${NEXUS_WARNINGS} -fobjc-arc)
    target_link_libraries(nexus_launch_watch PRIVATE "-framework AppKit" "-framework CoreGraphics")
    if(TARGET nexus)
        add_test(NAME window_functional_launch_shows_nothing COMMAND ${CMAKE_COMMAND} "-DTOOL=${policy_tool}"
            -DNEXUS=$<TARGET_FILE:nexus> -DWATCH=$<TARGET_FILE:nexus_launch_watch>
            "-DRULES=${PROJECT_SOURCE_DIR}/policy/rules" "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/launch-shows-nothing"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/launch_shows_nothing.cmake")
        set_tests_properties(window_functional_launch_shows_nothing PROPERTIES LABELS functional TIMEOUT 30)
    endif()

    # Command-Escape through AppKit's real key path to the program (src/key_forward.h): the stop key of 2026-11-29.
    add_executable(nexus_key_forward_tests key_forward_test.mm ../../src/key_forward_mac.mm)
    target_include_directories(nexus_key_forward_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_compile_options(nexus_key_forward_tests PRIVATE ${NEXUS_WARNINGS} -fobjc-arc)
    target_link_libraries(nexus_key_forward_tests PRIVATE "-framework AppKit" "-framework Carbon")
    add_test(NAME window_functional_key_forward COMMAND nexus_key_forward_tests)
    set_tests_properties(window_functional_key_forward PROPERTIES LABELS functional TIMEOUT 15)

    # Both refuse where NEXUS_TEST_DISPLAY is not 1, before any AppKit call (display_guard.h, display_refused.cmake).
    add_test(NAME window_unit_display_refused COMMAND ${CMAKE_COMMAND}
        "-DPROGRAMS=$<TARGET_FILE:nexus_platform_priority_tests>;$<TARGET_FILE:nexus_key_forward_tests>"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/display_refused.cmake)
    set_tests_properties(window_unit_display_refused PROPERTIES LABELS unit)
endif()

if(NEXUS_WINDOW_LOGIC)
    add_executable(nexus_frame_trace_tests test_frame_trace.cpp)
    target_compile_options(nexus_frame_trace_tests PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_frame_trace_tests PRIVATE nexus_window_logic)
    add_test(NAME frame_trace_unit COMMAND nexus_frame_trace_tests)
    set_tests_properties(frame_trace_unit PROPERTIES LABELS unit)
    add_test(NAME frame_trace_rotation COMMAND nexus_frame_trace_tests "${CMAKE_CURRENT_BINARY_DIR}/trace-fixture.jsonl")
    set_tests_properties(frame_trace_rotation PROPERTIES LABELS functional TIMEOUT 15)
endif()

# Opt-in GUI update fixtures. Only the smoke test packages them into temporary app copies.
if(TARGET nexus_client_module)
    foreach(step 1 2)
        set(fixture nexus_reload_fixture_${step})
        add_library(${fixture} MODULE EXCLUDE_FROM_ALL client_reload_fixture.cpp)
        target_link_libraries(${fixture} PRIVATE $<COMPILE_ONLY:nexus_frame>)
        target_include_directories(${fixture} PRIVATE "${PROJECT_BINARY_DIR}/generated/$<CONFIG>")
        target_compile_definitions(${fixture} PRIVATE FIXTURE_STEP=${step})
        target_compile_options(${fixture} PRIVATE ${NEXUS_WARNINGS})
        target_link_options(${fixture} PRIVATE "LINKER:-undefined,dynamic_lookup")
        set_target_properties(${fixture} PROPERTIES PREFIX "" SUFFIX ".bundle")
    endforeach()
endif()
