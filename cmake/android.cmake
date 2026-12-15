# Android: the client alone, a tablet first and then a phone (docs/android.md). Included from CMakeLists.txt when
# CMAKE_SYSTEM_NAME is Android, before the options, so that it sets their defaults here, as cmake/ios.cmake does for
# iOS; its own targets are made once CMakeLists.txt has made the libraries they use (cmake_language DEFER, at the end of
# the top directory).
#
#   cmake -S . -B build-android -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=<ndk>/build/cmake/android.toolchain.cmake \
#         -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 -DCMAKE_BUILD_TYPE=Release
#
# What an Android app cannot have is left out as on iOS, never built to fail at run time: the app has no ssh, shell or
# nexus-server to start, so there is no nexus-server here, no terminal tab and nothing over Prax's lib/process
# (src/build_parts.h NEXUS_PROCESSES is 0 under __ANDROID__). The window's logic that needs none of these is built on
# its own (nexus_android_logic), from the same sources as iOS's nexus_ios_logic.
#
# The app (NEXUS_ANDROID_WINDOW, on by default) is the shared library libnexus.so of a NativeActivity (src/main_android.cpp,
# over Prax's Android backend), packed into an APK with no Gradle by tools/android-apk.sh (docs/android.md, "The app").
#
# The tests are built as static programs and run on the build machine through qemu's user mode (qemu-aarch64), ctest's
# emulator: no device and no emulator of a whole system (docs/android.md, "Tests").

set(NEXUS_ANDROID ON)
if(NOT ANDROID_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "nexus: Android builds are arm64-v8a only; configure with -DANDROID_ABI=arm64-v8a")
endif()
# API 33 (Android 13) is the oldest: bionic has backtrace() from 33, which Prax's failure report uses
# (lib/core/backends/posix/src/core_posix_fail.cpp), and every tablet nexus is meant for runs 14 or newer.
if(NOT ANDROID_PLATFORM_LEVEL OR ANDROID_PLATFORM_LEVEL LESS 33)
    message(FATAL_ERROR "nexus: Android builds need API 33 or newer (bionic's backtrace); configure with "
        "-DANDROID_PLATFORM=android-33")
endif()

# The desktop window, its logic over lib/process, and the desktop link and nexus-server are not Android's. The
# defaults are set here, before CMakeLists.txt's options read them; turning one on fails. NEXUS_WINDOW is the desktop's
# window (the overlay, its terminals, over lib/process); Android's window is NEXUS_ANDROID_WINDOW below, from the iOS
# app's sources.
set(NEXUS_WINDOW OFF CACHE BOOL "Build the window (the app, its view, terminals and sprint tab, and their tests)")
set(NEXUS_WINDOW_LOGIC OFF CACHE BOOL "Build the window's logic over Prax's lib/process, and what uses it")
set(NEXUS_LINK OFF CACHE BOOL "Build nexus-server and the window's --server over mosh's transport")
foreach(desktop NEXUS_WINDOW NEXUS_WINDOW_LOGIC NEXUS_LINK NEXUS_TAILSCALE)
    if(${desktop})
        message(FATAL_ERROR "nexus: ${desktop} is not built for Android (cmake/android.cmake says why); configure "
            "without it")
    endif()
endforeach()
option(NEXUS_ANDROID_WINDOW "Build the Android app's window, libnexus.so (src/main_android.cpp), and its APK's manifest" ON)

# Starlark (cmake/policy.cmake) is Rust, built for aarch64-linux-android: its standard library must be installed for
# the toolchain that builds it (rustup target add aarch64-linux-android). rustup's cargo is chosen where rustup is, as
# for iOS (cmake/ios.cmake). The crates' C code (blake3's) is compiled by the NDK's clang for the same API.
set(NEXUS_RUST_TARGET aarch64-linux-android)
set(nexus_rustup_said "")
if(NOT NEXUS_CARGO)
    # Where cmake/policy.cmake looks for Cargo too: the fleet's ~/sdk/bin (nova-fleet sdk-toolchain), then rustup's own.
    find_program(nexus_rustup rustup HINTS "$ENV{HOME}/sdk/bin" "$ENV{HOME}/.cargo/bin")
    if(nexus_rustup)
        execute_process(COMMAND "${nexus_rustup}" which cargo OUTPUT_VARIABLE nexus_rustup_cargo
            OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE nexus_rustup_result
            ERROR_VARIABLE nexus_rustup_error ERROR_STRIP_TRAILING_WHITESPACE)
        if(nexus_rustup_result EQUAL 0 AND EXISTS "${nexus_rustup_cargo}")
            set(NEXUS_CARGO "${nexus_rustup_cargo}" CACHE FILEPATH "Cargo, whose toolchain has the Android target")
        else()
            set(nexus_rustup_said " (${nexus_rustup} which cargo: exit ${nexus_rustup_result}, \"${nexus_rustup_cargo}\" "
                "\"${nexus_rustup_error}\")")
        endif()
    else()
        set(nexus_rustup_said " (no rustup on the PATH, in ~/sdk/bin or in ~/.cargo/bin)")
    endif()
endif()
if(NOT NEXUS_CARGO)
    message(FATAL_ERROR "nexus: no Cargo for the Android build${nexus_rustup_said}. Install rustup "
        "(https://rustup.rs), then `rustup target add aarch64-linux-android`; or pass -DNEXUS_CARGO=<cargo> of a "
        "toolchain that has ${NEXUS_RUST_TARGET}")
endif()
cmake_path(GET NEXUS_CARGO PARENT_PATH nexus_cargo_bin)
find_program(NEXUS_RUSTC rustc HINTS "${nexus_cargo_bin}" NO_DEFAULT_PATH)
execute_process(COMMAND "${NEXUS_RUSTC}" --print target-libdir --target ${NEXUS_RUST_TARGET}
    OUTPUT_VARIABLE nexus_rust_libdir OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE nexus_rust_result ERROR_QUIET)
file(GLOB nexus_rust_std "${nexus_rust_libdir}/libstd-*.rlib")
if(NOT nexus_rust_result EQUAL 0 OR NOT nexus_rust_std)
    message(FATAL_ERROR "nexus: ${NEXUS_RUSTC} has no standard library for ${NEXUS_RUST_TARGET}, which the Android "
        "build of Starlark (policy/native) needs. With rustup: `rustup target add ${NEXUS_RUST_TARGET}`")
endif()
set(NEXUS_RUST_TARGET_ENV
    "CC_aarch64_linux_android=${CMAKE_C_COMPILER}"
    "CFLAGS_aarch64_linux_android=--target=aarch64-linux-android${ANDROID_PLATFORM_LEVEL}"
    "AR_aarch64_linux_android=${CMAKE_AR}")

# The tests run on the build machine through qemu's user mode, as static programs (bionic's libc.a): a dynamic Android
# program needs Android's own loader, which the build machine has not. No qemu-aarch64, no running the tests: the
# configure says so, and ctest has nothing it cannot run (a test that cannot run is a failure, never a skip).
# NDK r30's static libc.a carries bionic's own Rust standard library, so the policy runtime's (cmake/policy.cmake) and
# bionic's both define rust_eh_personality, the one symbol they share, and a static test program would not link. The
# two are the same function of the same std; the linker keeps the first. Only these test programs are static: the
# app is a shared library over Android's own libc.so, where the question does not arise.
string(APPEND CMAKE_EXE_LINKER_FLAGS " -static -Wl,--allow-multiple-definition")
find_program(NEXUS_QEMU_AARCH64 qemu-aarch64)
if(NEXUS_QEMU_AARCH64)
    set(CMAKE_CROSSCOMPILING_EMULATOR "${NEXUS_QEMU_AARCH64}")
else()
    message(WARNING "nexus: no qemu-aarch64 on this machine, so the Android build's tests are built and not run "
        "(apt install qemu-user)")
endif()

# zlib, which mosh's transport compresses with, is the NDK's static libz.a: the test programs are static (above), and the
# app carries it rather than reaching for the system's.
set(ZLIB_USE_STATIC_LIBS ON)
# The link's libraries (OpenSSL's libcrypto, libssh2: iOS's, at iOS's pins), then mosh's transport over them. Made
# here, not in the deferred function below: they are subdirectories, which deferred code cannot add.
include(${CMAKE_CURRENT_LIST_DIR}/ios_link.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/mosh.cmake)

function(nexus_android_targets)
    # The window's logic that starts no process: its home and config (client_home.h) and the preferences it keeps
    # (tab_order.h). The same sources as iOS's nexus_ios_logic (cmake/ios.cmake).
    add_library(nexus_android_logic STATIC src/tab_order.cpp src/client_home.cpp src/server_choice.cpp
        src/frame_trace.cpp src/transcript_find.cpp src/bus_line.cpp src/peer_talk.cpp)
    target_include_directories(nexus_android_logic PUBLIC src)
    target_compile_options(nexus_android_logic PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_android_logic PUBLIC nexus_config nexus_model nexus_accounts nexus_sync nexus_hitch
        nexus_reply_images nexus_scroll nexus_policy prax::json prax::core_cpp)

    # The link to nexus-server (src/link/client.h): iOS's sources exactly (cmake/ios.cmake nexus_ios_link), the in-app
    # ssh in place of /usr/bin/ssh, post-quantum key exchange only (docs/ios.md), the device's key a 0600 file.
    add_library(nexus_android_link STATIC src/link/mosh_link.cpp src/link/bootstrap.cpp src/link/client.cpp
        src/link/inapp_ssh.cpp)
    target_include_directories(nexus_android_link PUBLIC src)
    target_compile_options(nexus_android_link PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_android_link PUBLIC nexus_sync nexus_device_key mosh_transport Threads::Threads
        PRIVATE nexus_libssh2 nexus_libcrypto)

    # What the app reads at launch, apart from the activity (src/android_launch.h): the intent's extras as arguments,
    # the arguments, and the app's directories. Pure, for its unit test.
    add_library(nexus_android_launch STATIC src/android_launch.cpp)
    target_include_directories(nexus_android_launch PUBLIC src)
    target_compile_options(nexus_android_launch PRIVATE ${NEXUS_WARNINGS})

    # The soft keyboard's edits as the window's events (src/android_ime.h), apart from the activity's input connection.
    # Pure, for its unit test.
    add_library(nexus_android_ime STATIC src/android_ime.cpp)
    target_include_directories(nexus_android_ime PUBLIC src)
    target_compile_options(nexus_android_ime PRIVATE ${NEXUS_WARNINGS})

    # A finger's drag as the pan iOS makes of it (src/touch_pan.h), for a system that gives a finger only as pointer
    # events: shared code, over finger_scroll.h's constants and Prax's event types alone (headers; nothing linked).
    if(NEXUS_ANDROID_WINDOW)
        nexus_android_window()
    endif()
    include(${PROJECT_SOURCE_DIR}/tests/android/tests.cmake)
endfunction()

# The app's window: the iOS app's view, board and frame host (cmake/ios.cmake, the same sources), and the app itself, a
# NativeActivity's shared library.
function(nexus_android_window)
    # The window's tree: the same sources as the desktop's nexus_view and iOS's nexus_ios_view, the help sheet and its
    # banner (docs/nexus-banner.png, carried in the program as bytes) included.
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp
        COMMAND ${CMAKE_COMMAND} -DIN=${PROJECT_SOURCE_DIR}/docs/nexus-banner.png
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp -DNAME=kHelpBanner
            -P ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
        DEPENDS ${PROJECT_SOURCE_DIR}/docs/nexus-banner.png ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
        COMMENT "Embedding the help sheet's banner" VERBATIM)
    add_library(nexus_android_view STATIC src/view.cpp src/clip_write.cpp src/chat_markdown.cpp src/chat_selection.cpp src/window_app.cpp
        src/native_tabs.cpp src/font_prefetch.cpp src/help_sheet.cpp src/ui_layer.cpp
        ${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp)
    target_include_directories(nexus_android_view PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_options(nexus_android_view PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_android_view PUBLIC nexus_policy nexus_android_logic nexus_sync nexus_hitch
        nexus_reply_images prax::image_select prax::compress_select prax::markdown prax::studio_kit prax::ui prax::ui_cpp
        prax::layout prax::font prax::font_select prax::text prax::text_select prax::draw prax::app prax::core_cpp)

    # The sprint tab's page (board.h), the board at the address the server sends, as on iOS (no lookup: sprint.h
    # findSprintBoard runs a process). Prax's TLS is off on Android for now (CMakeLists.txt), so it reaches http only.
    add_library(nexus_android_board STATIC src/board.cpp src/sprint.cpp)
    target_compile_definitions(nexus_android_board PRIVATE NEXUS_DISPLAY_VERSION="v${PROJECT_VERSION}")
    target_include_directories(nexus_android_board PUBLIC src)
    target_compile_options(nexus_android_board PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_android_board PUBLIC nexus_android_view nexus_scroll prax::html prax::html_quickjs
        prax::svg_quickjs prax::url_quickjs prax::dom prax::fetch prax::fetch_select prax::net prax::net_select
        prax::tls prax::tls_select prax::http prax::http_select prax::task_select prax::image_select
        prax::compress_select prax::text prax::text_select prax::font prax::font_select prax::draw prax::layout prax::ui prax::studio_kit prax::app
        prax::core_cpp)

    # What the window does around the view each frame (frame_host.h), with the board and without terminals or uploads
    # (NEXUS_PROCESSES is 0 here), its offscreen frame (offscreen.h), and what it keeps in its home
    # (client_home_keep.h).
    add_library(nexus_android_frame STATIC src/frame_host.cpp src/client_home_keep.cpp src/url_opener.cpp
        src/offscreen.cpp src/state_window.cpp)
    target_include_directories(nexus_android_frame PUBLIC src)
    target_compile_options(nexus_android_frame PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_android_frame PUBLIC nexus_android_view nexus_android_board nexus_sync nexus_hitch
        nexus_signin_gate prax::image_select prax::compress_select prax::gpu_select prax::draw_select Threads::Threads)

    # The app: libnexus.so, the library android.app.NativeActivity loads (the manifest's android.app.lib_name). Prax's
    # Android backend links native_app_glue and keeps its ANativeActivity_onCreate, the activity's entry, exported
    # from the library (lib/app/CMakeLists.txt); android_main is src/main_android.cpp's.
    # The window's sounds, as the desktop's and iOS's (src/ui_sounds.h): the voice over an AAudio playback stream of the
    # system's own sounds (src/ui_audio_android.cpp, src/ui_audio_aaudio.h), the NDK's libaaudio.
    add_library(nexus_android SHARED src/main_android.cpp src/ui_sounds.cpp src/ui_audio.cpp src/ui_audio_android.cpp)
    target_compile_options(nexus_android PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_android PRIVATE nexus_android_frame nexus_android_view nexus_android_link
        nexus_android_launch nexus_android_ime nexus_touch_pan nexus_sound_choices nexus_ui_audio_session
        nexus_ui_audio_cue nexus_ui_audio_aaudio prax::studio_app prax::app_select prax::font_select prax::gpu_select
        prax::draw_select prax::image_select prax::compress_select android aaudio log)
    if(TARGET prax::app_android)
        target_link_libraries(nexus_android PRIVATE prax::app_android)
    endif()
    set_target_properties(nexus_android PROPERTIES OUTPUT_NAME nexus)
    # The activity's entry is the library's only export (cmake/android_exports.map): everything else stays inside it,
    # and what nothing reaches is left out.
    target_link_options(nexus_android PRIVATE "LINKER:--version-script=${PROJECT_SOURCE_DIR}/cmake/android_exports.map"
        "LINKER:--gc-sections")
    set_property(TARGET nexus_android APPEND PROPERTY LINK_DEPENDS ${PROJECT_SOURCE_DIR}/cmake/android_exports.map)
    # The app plays the window's sounds: libnexus.so holds the voice over AAudio (cmake/ui_audio_packaged.cmake), checked
    # after each link and as a unit test, which fails MISSING on a library without them (every build before 2026-12-03).
    add_custom_command(TARGET nexus_android POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus_android>
            -P ${PROJECT_SOURCE_DIR}/cmake/ui_audio_packaged.cmake
        VERBATIM)
    add_test(NAME build_unit_ui_audio_packaged_android
        COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus_android>
            -P ${PROJECT_SOURCE_DIR}/cmake/ui_audio_packaged.cmake)
    set_tests_properties(build_unit_ui_audio_packaged_android PROPERTIES LABELS unit TIMEOUT 30)

    # The APK's manifest (cmake/android_manifest.xml.in), with the version, for tools/android-apk.sh: its version code
    # is the version's three numbers, two digits each for the second and the third.
    math(EXPR NEXUS_ANDROID_VERSION_CODE
        "${PROJECT_VERSION_MAJOR} * 10000 + ${PROJECT_VERSION_MINOR} * 100 + ${PROJECT_VERSION_PATCH}")
    configure_file(${PROJECT_SOURCE_DIR}/cmake/android_manifest.xml.in ${CMAKE_BINARY_DIR}/android/AndroidManifest.xml
        @ONLY)
endfunction()
cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL nexus_android_targets)
