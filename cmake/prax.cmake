# Prax, fetched at one of two pins, each a commit of the fork robotgamedevelopers/prax by its archive and the archive's
# SHA-256. Prax is never patched here: a pin is a commit, and a fix is a commit of the fork.
#
# NEXUS_PRAX_PIN picks the pin:
#   fork      the default, and the build every required CI job makes: the fork's nexus-android (below).
#   main      the fork's main (522c41e8): upstream pdoane/prax main (f302e457, #170) with the fifteen branches
#             offered to Patrick as upstream pull requests merged (#137, #171 to #184), the seven nexus commits ported
#             onto upstream's split backend layout (the Android app backend and the Wayland fixes, from the fork's
#             nexus-v2-upstream), and the two presenter fixes cut again for lib/draw (e33c3b72, a Wayland presenter
#             presents the newest frame; d270d583, a presenter's swap chain follows its window's surface, by
#             prDrawPresenterSetSurface), with da2c9c6d (a spawned process's environment on POSIX) and 91fac67a (a UIKit
#             display link asks for the screen's fastest rate once the screen is known, so an iPhone or iPad at 120 Hz
#             is driven at 120 Hz, not 60). The fork's FORK.md lists what main carries. The port of v2 onto upstream's
#             layout (working/prax-latest/V2-PORT-PLAN.md, section 5) builds against it: nexus's sources see
#             NEXUS_PRAX_UPSTREAM=1 (upstream's layout) and choose their side of each difference in src/prax_compat.h.
#             v2 does not build at this pin until the port's slices are in; the prax-upstream workflow
#             (.github/workflows/prax-upstream.yml, not required) builds it, keeping going past each failure, and
#             reports which targets compile.
# The flip (the plan's N8) makes main the default and deletes the fork pin.
#
# The default's archive URL is read from this file by CI (.github/actions/windows-build and hosted-caches, which fetch
# or key on the pin): each pin's URL is the line `set(nexus_prax_url_<pin> <url>)`, and the default is the value of the
# `set(NEXUS_PRAX_PIN <pin> CACHE ...)` line.
#
# The fork pin, 6235d93c (branch nexus-laid-out-fragment, a descendant of nexus-android fd5c91c6; v1's pin, #2378):
# Prax pull request 112's head (ccc5fbb7, its Linux backends) with two fixes that the Linux window needs, from the
# fork robotgamedevelopers/prax (branch test-bc: each fix a branch of its own, offered to Prax): a surface has no
# buffer when it takes its role again (mutter dropped the connection on the second show of an overlay that hid
# from inside a frame), and a Wayland window's swap chain presents the newest frame (the first present after a hide
# and a show blocked the window's thread for good). And a third (the fork's wayland-hidden-frame-geometry,
# 25323d7b): a window made hidden commits a first libdecor state at its size before it hides, because libdecor
# 0.2.2 sets a 0x0 window geometry on a frame not yet committed, which wlroots compositors (sway) answer by dropping
# the client at the overlay's first show; mutter ignored it. Tested live on GNOME 46 and sway 1.9, Ubuntu 24.04,
# scales 1, 1.25 and 2. And a fourth (the fork's wayland-layer-shell-overlay, 2fdca7b8): where the compositor has
# wlr-layer-shell (sway, river, labwc, Hyprland, KDE), an Overlay window is a layer surface of the overlay layer,
# over the whole output, bars and panels included, taking the keyboard once focused; GNOME keeps the fullscreen
# toplevel. Tested headless on sway 1.11 and labwc 0.9.3, Ubuntu 26.04. And a fifth (the fork's slang-stamp,
# d428e1a3): pr_slang's command outputs a stamp it touches on every run, with the shader header its byproduct, so a
# build tool that compares times (MSBuild on Windows) stops compiling the shaders on every build once an input is
# newer than an unchanged header. And two for iOS on top (the fork's nexus-uikit-touch-2, fd8a9cdc): a finger's drag
# pans, as Scroll events with UIKit's own coast, where the ui context asks for it (prUiSetTouchPans); and no shortcuts
# bar over the keyboard while nothing is edited; and a third (nexus-uikit-touch-3, 84f3f94d): the frame says whether a
# hardware keyboard is attached (PrAppFrame::hardwareKeyboard), and while one is no shortcuts bar shows even while
# text is edited; and a fourth (nexus-uikit-touch-4, bcbb0269): that fact turns false once the system raises its
# on-screen keyboard anyway (the Simulator's Mac keyboard), until a keyboard is attached again. Tested on the iOS
# 27.2 simulator beside Safari. And the Android client's six (the fork's nexus-android-kb, c99549fe: d428e1a3 merged
# with each, then with bcbb0269), with the Android frame's hardwareKeyboard on top, the keyboard the activity
# reported: android-surface, a PrSurfaceKind_AndroidWindow surface (the activity's ANativeWindow) that the Vulkan
# backend presents through VK_KHR_android_surface; android-app, lib/app's Android backend over NativeActivity and
# the NDK's native_app_glue (pr/app_android.h: android_main hands the glue's activity over with
# prAppAndroidSetActivity, then prAppCreate's default backend is Android's; the program's Java side gives the insets
# and the hardware keyboard), its lifecycle a TLA+ module of its own; android-font, lib/font's Android backend
# (PrFontSystemBackend_Android, the default there), the system's fonts as /system/etc/fonts.xml lists them;
# vulkan-vertex-stores-optional, vertexPipelineStoresAndAtomics asked for only where the device has it (the
# Mali-G1-Ultra has not, and Prax fell back to drawing nothing); studio-surface-change, a window's swap chain follows
# its surface (Android gives a new window on every resume); and android-audio, lib/audio's AAudio backend, Android's
# output. And one for macOS on top (the fork's nexus-pin-modifier-repeat, 77764d7c: c99549fe with pdoane/prax#137
# cherry-picked): a modifier's flagsChanged no longer asks AppKit whether it repeats, which raised
# NSInternalInconsistencyException, so a modifier's key-down reaches the program. And one for the prompt on
# top (the fork's nexus-laid-out-fragment, 6235d93c): a text moved, since the last layout, into a box made in the slot of
# the box it left is not in the last layout; a line or a caret asked of it read a fragment that was not there and ended
# the window (app_window_prax_prompt_test's run of random deletes).
set(NEXUS_PRAX_PIN fork CACHE STRING "The Prax pin: fork (the default, 6235d93c) or main (the fork's main)")
set_property(CACHE NEXUS_PRAX_PIN PROPERTY STRINGS fork main)

set(nexus_prax_url_fork https://codeload.github.com/robotgamedevelopers/prax/tar.gz/6235d93ce679fcc0a5d077c598563570aff4fca9)
set(nexus_prax_sha256_fork 698a856c1abf6eea2948d2c619a5a40479c7cd60beaf43d5d1a089957ba36d05)
# The main pin: a commit of the fork's main, 522c41e8. Each Prax change the port needs is merged into the fork's main
# (FORK.md) and bumped here, as a pull request of its own, to that newer commit.
set(nexus_prax_url_main https://codeload.github.com/robotgamedevelopers/prax/tar.gz/522c41e83fabefdcc78be37ec9c68e6a8d24c467)
set(nexus_prax_sha256_main 6e25d11ecf9212aaa04b9d6f47de756db4af39baa7897ca2d8f1bc92fa6d504e)

if(NOT NEXUS_PRAX_PIN MATCHES "^(fork|main)$")
    message(FATAL_ERROR "NEXUS_PRAX_PIN is '${NEXUS_PRAX_PIN}', not fork or main")
endif()

if(NEXUS_PRAX_PIN STREQUAL "fork")
    # The sprint tab's page runs its scripts in QuickJS (PR_JS) at the fork pin; PR_JS no longer exists upstream.
    set(PR_JS ON CACHE BOOL "" FORCE)
endif()

if(NEXUS_PRAX_PIN STREQUAL "main")
    # Upstream's configure runs its generators in Python 3 (Prax's cmake/generate.cmake), and they keep a cache in the
    # fetched tree (third_party/generated): say so by name here rather than deep in Prax's configure.
    find_package(Python3 COMPONENTS Interpreter)
    if(NOT Python3_Interpreter_FOUND)
        message(FATAL_ERROR "NEXUS_PRAX_PIN=main: Prax's configure at this pin needs Python 3, which was not found")
    endif()
endif()

FetchContent_Declare(prax
    URL ${nexus_prax_url_${NEXUS_PRAX_PIN}}
    URL_HASH SHA256=${nexus_prax_sha256_${NEXUS_PRAX_PIN}}
    # Its files are as new as the unpacking, not as the archive says: a build directory kept over a change of pin would
    # find nothing newer than its objects and go on linking the old Prax.
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    # SYSTEM: Prax's headers use Clang nullability, which -Wpedantic rejects in our code otherwise.
    SYSTEM
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(prax)

if(NEXUS_PRAX_PIN STREQUAL "main")
    # The fetched tree must be writable: upstream's generators write their cache into it (above).
    set(nexus_prax_probe "${prax_SOURCE_DIR}/third_party/.nexus-writable")
    file(WRITE "${nexus_prax_probe}" "")
    if(NOT EXISTS "${nexus_prax_probe}")
        message(FATAL_ERROR "NEXUS_PRAX_PIN=main: Prax's fetched tree ${prax_SOURCE_DIR} is not writable")
    endif()
    file(REMOVE "${nexus_prax_probe}")

    # nexus's own sources choose their side of each difference by this (src/prax_compat.h). Set after Prax is added, so
    # only nexus's directories see it; the fork pin defines nothing, so its builds are unchanged.
    add_compile_definitions(NEXUS_PRAX_UPSTREAM=1)

    # Libraries upstream deleted that nexus still links until the port's slices replace them: the studio app and window
    # (#131), the kit and terminal under lib/studio (moved by #161), and the QuickJS script engine and its binds (#140,
    # #141). Each is an empty stand-in here, so the configure goes through and each target that still needs one fails
    # in its own compile (its headers are gone) rather than the whole configure failing: the prax-upstream job's
    # per-target table then says which targets compile. The fork pin has the real libraries.
    foreach(gone studio_app studio_kit studio_terminal html_quickjs svg_quickjs url_quickjs)
        if(NOT TARGET prax::${gone})
            add_library(nexus_prax_gone_${gone} INTERFACE)
            add_library(prax::${gone} ALIAS nexus_prax_gone_${gone})
        endif()
    endforeach()
else()
    # Upstream moved each module's default constructor into prax::<m>_select (lib/<m>/select, the plan's N4).
    # At the fork pin those constructors live in prax::<m>, so each selector name stands for its module here and
    # targets link prax::<m>_select once for both pins. The flip (the plan's N8) deletes these.
    foreach(sel font text task net http tls fetch process audio)
        if(NOT TARGET prax::${sel}_select)
            add_library(nexus_prax_select_${sel} INTERFACE)
            if(TARGET prax::${sel})
                target_link_libraries(nexus_prax_select_${sel} INTERFACE prax::${sel})
            endif()
            add_library(prax::${sel}_select ALIAS nexus_prax_select_${sel})
        endif()
    endforeach()
endif()
