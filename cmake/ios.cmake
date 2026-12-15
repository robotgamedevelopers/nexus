# iOS and iPadOS: the client alone, one universal app for iPhone and iPad (docs/ios.md). Included from CMakeLists.txt
# when CMAKE_SYSTEM_NAME is iOS, before the options, so that it sets their defaults here; its own targets are made
# once CMakeLists.txt has made the libraries they use (cmake_language DEFER, at the end of the top directory).
#
#   cmake -S . -B build-ios-sim -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphonesimulator \
#         -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_BUILD_TYPE=Release            (the simulator, where tests run)
#   cmake -S . -B build-ios -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
#         -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_BUILD_TYPE=Release            (devices: builds, signed ad hoc)
#
# What iOS cannot have is left out by design, never built to fail at run time: the system starts no processes for an
# app, so there is no nexus-server here, no terminal tab (a local shell), no sprint tab (its board's address comes from
# running nova-sprint), and nothing over Prax's lib/process. The window's logic that needs none of these (its home and
# its saved preferences, src/client_home.h and src/tab_order.h) is built on its own (nexus_ios_logic), and
# src/build_parts.h says which parts a build holds (NEXUS_PROCESSES). The link to nexus-server is the desktop's (mosh's
# transport after `nexus-server new` over ssh), with the ssh inside the app (src/link/inapp_ssh.h) and the libraries the
# desktop takes from the machine built here (cmake/ios_link.cmake).

set(NEXUS_IOS ON)

# A host include path in the environment (CPATH and its kin, which a Homebrew shell setup may set) is searched before
# -isystem, so the Mac's own libssh2.h and OpenSSL headers would stand in for the pinned ones this build compiles
# (cmake/ios_link.cmake): libssh2 then fails to compile, or worse, the link's code compiles against another version's
# headers. Refused here, with what to do, rather than built against the wrong headers.
foreach(nexus_include_var CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH OBJC_INCLUDE_PATH)
    if(NOT "$ENV{${nexus_include_var}}" STREQUAL "")
        message(FATAL_ERROR "nexus: ${nexus_include_var} is set ($ENV{${nexus_include_var}}); its headers are searched "
            "before the iOS build's pinned libssh2 and OpenSSL and would stand in for them. Configure and build with it "
            "unset: env -u ${nexus_include_var} cmake ...")
    endif()
endforeach()
if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    message(FATAL_ERROR "nexus: iOS builds are arm64 only (devices and Apple Silicon's simulator); configure with "
        "-DCMAKE_OSX_ARCHITECTURES=arm64")
endif()
if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
    set(NEXUS_IOS_SIMULATOR ON)
    set(NEXUS_RUST_TARGET aarch64-apple-ios-sim)
else()
    set(NEXUS_IOS_SIMULATOR OFF)
    set(NEXUS_RUST_TARGET aarch64-apple-ios)
endif()
set(NEXUS_RUST_TARGET_ENV "IPHONEOS_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")

# The desktop window (the overlay over AppKit, its terminals and sprint tab), its logic over lib/process, and the
# desktop link and nexus-server (NEXUS_LINK: the link over /usr/bin/ssh, with the server) are not iOS's. The defaults are set here, before CMakeLists.txt's options read them; turning one on fails.
set(NEXUS_WINDOW OFF CACHE BOOL "Build the window (the app, its view, terminals and sprint tab, and their tests)")
set(NEXUS_WINDOW_LOGIC OFF CACHE BOOL "Build the window's logic over Prax's lib/process, and what uses it")
set(NEXUS_LINK OFF CACHE BOOL "Build nexus-server and the window's --server over mosh's transport")
foreach(desktop NEXUS_WINDOW NEXUS_WINDOW_LOGIC NEXUS_LINK NEXUS_TAILSCALE)
    if(${desktop})
        message(FATAL_ERROR "nexus: ${desktop} is not built for iOS (cmake/ios.cmake says why); configure without it")
    endif()
endforeach()

# Starlark (cmake/policy.cmake) is Rust, built for the iOS target: its standard library must be installed for the
# toolchain that builds it. rustup's is chosen where rustup is, since a standalone toolchain (such as the fleet's in
# ~/sdk) holds the host's standard library only.
if(NOT NEXUS_CARGO)
    find_program(nexus_rustup rustup HINTS "$ENV{HOME}/.cargo/bin")
    if(nexus_rustup)
        execute_process(COMMAND "${nexus_rustup}" which cargo OUTPUT_VARIABLE nexus_rustup_cargo
            OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE nexus_rustup_result ERROR_QUIET)
        if(nexus_rustup_result EQUAL 0 AND EXISTS "${nexus_rustup_cargo}")
            set(NEXUS_CARGO "${nexus_rustup_cargo}" CACHE FILEPATH "Cargo, whose toolchain has the iOS target")
        endif()
    endif()
endif()
if(NOT NEXUS_CARGO)
    message(FATAL_ERROR "nexus: no Cargo for the iOS build. Install rustup (https://rustup.rs), then "
        "`rustup target add aarch64-apple-ios aarch64-apple-ios-sim`; or pass -DNEXUS_CARGO=<cargo> of a toolchain "
        "that has ${NEXUS_RUST_TARGET}")
endif()
cmake_path(GET NEXUS_CARGO PARENT_PATH nexus_cargo_bin)
find_program(NEXUS_RUSTC rustc HINTS "${nexus_cargo_bin}" NO_DEFAULT_PATH)
execute_process(COMMAND "${NEXUS_RUSTC}" --print target-libdir --target ${NEXUS_RUST_TARGET}
    OUTPUT_VARIABLE nexus_rust_libdir OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE nexus_rust_result ERROR_QUIET)
file(GLOB nexus_rust_std "${nexus_rust_libdir}/libstd-*.rlib")
if(NOT nexus_rust_result EQUAL 0 OR NOT nexus_rust_std)
    message(FATAL_ERROR "nexus: ${NEXUS_RUSTC} has no standard library for ${NEXUS_RUST_TARGET}, which the iOS build "
        "of Starlark (policy/native) needs. With rustup: `rustup target add ${NEXUS_RUST_TARGET}`")
endif()

# Tests built for the simulator run on a simulator device, through Prax's own runner (tools/build/simulator.py, which
# boots an available iOS device unless PR_SIMULATOR_DEVICE names one, by name or UDID). Its environment reaches the
# program only for PR_ and MTL_ variables, so nexus's tests take what they need as arguments. A device build's tests
# are built, not run.
if(NEXUS_IOS_SIMULATOR)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(CMAKE_CROSSCOMPILING_EMULATOR "${Python3_EXECUTABLE};${prax_SOURCE_DIR}/tools/build/simulator.py;--platform;ios")
endif()

# The link's libraries (OpenSSL's libcrypto, libssh2), then mosh's transport over them. Made here, not in
# the deferred function below: they are subdirectories, which deferred code cannot add.
include(${CMAKE_CURRENT_LIST_DIR}/ios_link.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/mosh.cmake)

# The commit the app is built from, in its Info.plist (NexusCommit), so that what a device runs can be read off it
# (plutil -extract NexusCommit raw nexus.app/Info.plist). Read at configure: configure again after a new commit.
execute_process(COMMAND git -C "${PROJECT_SOURCE_DIR}" rev-parse HEAD OUTPUT_VARIABLE NEXUS_IOS_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE nexus_git_result ERROR_QUIET)
if(NOT nexus_git_result EQUAL 0 OR NOT NEXUS_IOS_COMMIT)
    message(FATAL_ERROR "nexus: the iOS build names the commit it is built from, and git rev-parse HEAD failed in "
        "${PROJECT_SOURCE_DIR}")
endif()

function(nexus_ios_targets)
    # The window's logic that starts no process: its home and config (client_home.h) and the preferences it keeps
    # (tab_order.h). The same sources as the desktop's nexus_window_logic, less command.cpp, remote.cpp and sprint.cpp.
    add_library(nexus_ios_logic STATIC src/tab_order.cpp src/client_home.cpp src/server_choice.cpp src/frame_trace.cpp
        src/transcript_find.cpp src/bus_line.cpp src/peer_talk.cpp)
    target_include_directories(nexus_ios_logic PUBLIC src)
    target_compile_options(nexus_ios_logic PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_logic PUBLIC nexus_config nexus_model nexus_accounts prax::json prax::core_cpp)

    # The client lock's iOS part (src/ios_lock.h): what the app's lifecycle, the screen lock, input and time mean to
    # nexus::ClientLock. Apart from the app, for its unit test.
    add_library(nexus_ios_lock STATIC src/ios_lock.cpp)
    target_include_directories(nexus_ios_lock PUBLIC src)
    target_compile_options(nexus_ios_lock PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_lock PUBLIC nexus_model prax::surface)

    # The window's tree: the same sources as the desktop's nexus_view, the help sheet and its banner
    # (docs/nexus-banner.png, carried in the program as bytes) included.
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp
        COMMAND ${CMAKE_COMMAND} -DIN=${PROJECT_SOURCE_DIR}/docs/nexus-banner.png
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp -DNAME=kHelpBanner
            -P ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
        DEPENDS ${PROJECT_SOURCE_DIR}/docs/nexus-banner.png ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
        COMMENT "Embedding the help sheet's banner" VERBATIM)
    add_library(nexus_ios_view STATIC src/view.cpp src/clip_write.cpp src/chat_markdown.cpp src/chat_selection.cpp src/window_app.cpp
        src/native_tabs.cpp src/font_prefetch.cpp src/help_sheet.cpp src/ui_layer.cpp
        ${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp)
    target_include_directories(nexus_ios_view PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_options(nexus_ios_view PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_view PUBLIC nexus_policy nexus_ios_logic nexus_sync nexus_hitch nexus_reply_images nexus_scroll
        prax::image_select prax::compress_select prax::markdown prax::studio_kit prax::ui prax::ui_cpp prax::layout
        prax::font prax::font_select prax::text prax::text_select prax::draw prax::app prax::core_cpp)

    # The sprint tab's page (board.h): the desktop's, with the board's address from the server alone (no lookup here:
    # sprint.h findSprintBoard runs a process), over Prax's page stack as the desktop's nexus_board.
    add_library(nexus_ios_board STATIC src/board.cpp src/sprint.cpp)
    target_compile_definitions(nexus_ios_board PRIVATE NEXUS_DISPLAY_VERSION="v${PROJECT_VERSION}")
    target_include_directories(nexus_ios_board PUBLIC src)
    target_compile_options(nexus_ios_board PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_board PUBLIC nexus_ios_view nexus_scroll prax::html prax::html_quickjs prax::svg_quickjs
        prax::url_quickjs prax::dom prax::fetch prax::fetch_select prax::net prax::net_select prax::tls prax::tls_select
        prax::http prax::http_select prax::task_select prax::image_select prax::compress_select
        prax::text prax::text_select prax::font prax::font_select prax::draw prax::layout prax::ui prax::studio_kit prax::app prax::core_cpp)

    # What the window does around the view each frame (frame_host.h), with the board, without uploads or terminals of
    # its own (NEXUS_PROCESSES is 0 here, platform.h), with the server's terminals (remote_terminals.h, Prax's terminal
    # view with no program), its offscreen frame (offscreen.h), and what it keeps in its home (client_home_keep.h).
    add_library(nexus_ios_frame STATIC src/frame_host.cpp src/client_home_keep.cpp src/url_opener.cpp src/offscreen.cpp
        src/state_window.cpp src/remote_terminals.cpp)
    target_include_directories(nexus_ios_frame PUBLIC src)
    target_compile_options(nexus_ios_frame PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_frame PUBLIC nexus_ios_view nexus_ios_board nexus_sync nexus_hitch nexus_signin_gate
        prax::studio_terminal prax::vterm prax::image_select prax::compress_select prax::gpu_select prax::draw_select Threads::Threads)

    # The link to nexus-server (src/link/client.h), the desktop's sources, with the in-app ssh in place of
    # /usr/bin/ssh. Apart from the window, so that another front (a watch's, say) links it alone.
    # The device's key in the Keychain (src/link/keychain_store.h), this device only.
    add_library(nexus_ios_link STATIC src/link/mosh_link.cpp src/link/bootstrap.cpp src/link/client.cpp
        src/link/inapp_ssh.cpp src/link/keychain_store.cpp)
    target_include_directories(nexus_ios_link PUBLIC src)
    target_compile_options(nexus_ios_link PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_link PUBLIC nexus_sync nexus_device_key mosh_transport Threads::Threads
        "-framework Security" "-framework CoreFoundation" PRIVATE nexus_libssh2 nexus_libcrypto)

    # The app: one window filling its scene, on iPhone and iPad (cmake/ios_info.plist.in), signed ad hoc as the
    # simulator requires. A device needs the developer's signature (NEXUS_IOS_TEAM below, docs/ios.md).
    # Voice (docs/voice.md): the matcher and the voice turn (nexus_voice, pure C++), the OS's speech behind its seam
    # (src/voice/speech.h, Apple's Speech and AVFoundation), and the window's glue (src/voice_window.h). The first two
    # take no Prax and no window, so that a watch client links them alone.
    add_library(nexus_ios_speech STATIC src/voice/speech_apple.mm)
    set_source_files_properties(src/voice/speech_apple.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_include_directories(nexus_ios_speech PUBLIC src)
    target_compile_options(nexus_ios_speech PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_speech PUBLIC nexus_voice "-framework Speech" "-framework AVFoundation"
        "-framework Foundation")
    add_library(nexus_ios_voice STATIC src/voice_window.cpp)
    target_compile_options(nexus_ios_voice PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_voice PUBLIC nexus_ios_view nexus_voice)

    # The window's sounds, as the desktop's (src/ui_sounds.h): the voice over an AudioQueue (src/ui_audio_queue.cpp), and
    # the audio session set to mix with other apps (platform_ios.mm mixSoundsWithOthers, AVFoundation).
    add_executable(nexus_ios MACOSX_BUNDLE src/main_ios.cpp src/platform_ios.mm src/lock_ios.mm
        src/ui_sounds.cpp src/ui_audio.cpp src/ui_audio_queue.cpp)
    set_source_files_properties(src/platform_ios.mm src/lock_ios.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_compile_options(nexus_ios PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios PRIVATE nexus_ios_frame nexus_ios_view nexus_ios_link nexus_ios_lock nexus_ios_voice nexus_ios_speech
        nexus_sound_choices nexus_ui_audio_session nexus_ui_audio_cue
        prax::studio_app
        prax::app_select prax::font_select prax::gpu_select prax::draw_select prax::image_select prax::compress_select "-framework UIKit"
        "-framework LocalAuthentication" "-framework AudioToolbox" "-framework AVFoundation" "-framework UserNotifications")
    # The app icon (docs/icon/nexus.svg, Stella's): the loose PNGs (docs/icon/ios, made by tools/app-icon.py, no alpha)
    # at the bundle's top level where cmake/ios_info.plist.in's CFBundleIconFiles names them, and Assets.car, which its
    # CFBundleIconName names (nexus_app_icon below).
    file(GLOB nexus_ios_icons "${PROJECT_SOURCE_DIR}/docs/icon/ios/AppIcon*@*.png")
    target_sources(nexus_ios PRIVATE ${nexus_ios_icons})
    set_source_files_properties(${nexus_ios_icons} PROPERTIES MACOSX_PACKAGE_LOCATION "")
    set_target_properties(nexus_ios PROPERTIES
        OUTPUT_NAME nexus
        MACOSX_BUNDLE_INFO_PLIST ${PROJECT_SOURCE_DIR}/cmake/ios_info.plist.in
        MACOSX_BUNDLE_GUI_IDENTIFIER com.robotgamedevelopers.nexus
        MACOSX_BUNDLE_BUNDLE_NAME nexus
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION})
    # The app plays the window's sounds: its binary holds the voice over an AudioQueue (cmake/ui_audio_packaged.cmake).
    add_custom_command(TARGET nexus_ios POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus_ios> -P ${PROJECT_SOURCE_DIR}/cmake/ui_audio_packaged.cmake
        VERBATIM)
    add_test(NAME build_unit_ui_audio_packaged_ios
        COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus_ios> -P ${PROJECT_SOURCE_DIR}/cmake/ui_audio_packaged.cmake)
    set_tests_properties(build_unit_ui_audio_packaged_ios PROPERTIES LABELS unit TIMEOUT 30)
    include(${PROJECT_SOURCE_DIR}/cmake/apple_app_icon.cmake)
    if(NEXUS_IOS_SIMULATOR)
        nexus_app_icon(nexus_ios iphonesimulator iphone ipad)
    else()
        nexus_app_icon(nexus_ios iphoneos iphone ipad)
    endif()
    add_custom_command(TARGET nexus_ios POST_BUILD
        COMMAND codesign --force --sign - $<TARGET_BUNDLE_DIR:nexus_ios> VERBATIM)

    # The headless frame of a state file, `nexus --screenshot --state` on iOS: the same offscreen render, run on a
    # simulator device by the test below.
    add_executable(nexus_ios_shot tests/ios/state_shot.cpp)
    target_compile_options(nexus_ios_shot PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ios_shot PRIVATE nexus_ios_frame prax::png)
    include(${PROJECT_SOURCE_DIR}/tests/ios/tests.cmake)
endfunction()
cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL nexus_ios_targets)
