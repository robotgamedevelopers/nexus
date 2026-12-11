# Prax, fetched at one of two pins, each a commit of the fork robotgamedevelopers/prax by its archive and the archive's
# SHA-256. Prax is never patched here: a pin is a commit, and a fix is a commit of the fork.
#
# NEXUS_PRAX_PIN picks the pin:
#   fork      the default, and the build every required CI job makes: the fork's nexus-android (below).
#   main      the fork's main (cc3f70a3): upstream pdoane/prax main (f302e457, #170) with the fifteen branches
#             offered to Patrick as upstream pull requests merged (#137, #171 to #184), the seven nexus commits ported
#             onto upstream's split backend layout (the Android app backend and the Wayland fixes, from the fork's
#             nexus-v2-upstream), and the two presenter fixes cut again for lib/draw (e33c3b72, a Wayland presenter
#             presents the newest frame; d270d583, a presenter's swap chain follows its window's surface, by
#             prDrawPresenterSetSurface). The fork's FORK.md lists what main carries. The port of v2 onto upstream's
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
# The fork pin, fd5c91c6 (branch nexus-android):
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
# bar over the keyboard while nothing is edited. Tested on the iOS 27.2 simulator beside Safari. And the Android
# client's six (the fork's nexus-android, fd5c91c6: d428e1a3 merged with each, then with fd8a9cdc; each a branch of
# its own offered to Prax): android-surface, a PrSurfaceKind_AndroidWindow surface (the activity's ANativeWindow)
# that the Vulkan backend presents through VK_KHR_android_surface; android-app, lib/app's Android backend over
# NativeActivity and the NDK's native_app_glue (pr/app_android.h: android_main hands the glue's activity over with
# prAppAndroidSetActivity, then prAppCreate's default backend is Android's; the program's Java side gives the insets
# and the hardware keyboard), its lifecycle a TLA+ module of its own; android-font, lib/font's Android backend
# (PrFontSystemBackend_Android, the default there), the system's fonts as /system/etc/fonts.xml lists them;
# vulkan-vertex-stores-optional, vertexPipelineStoresAndAtomics asked for only where the device has it (the
# Mali-G1-Ultra has not, and Prax fell back to drawing nothing); studio-surface-change, a window's swap chain follows
# its surface (Android gives a new window on every resume); and android-audio, lib/audio's AAudio backend, Android's
# output. Prax is not patched here: the pin is a commit.
set(NEXUS_PRAX_PIN fork CACHE STRING "The Prax pin: fork (the default, fd5c91c6) or main (the fork's main)")
set_property(CACHE NEXUS_PRAX_PIN PROPERTY STRINGS fork main)

set(nexus_prax_url_fork https://codeload.github.com/robotgamedevelopers/prax/tar.gz/fd5c91c6d677d03f9888ea942d96af699e067f9e)
set(nexus_prax_sha256_fork 01d14feacb2b18127b1347c86bd0f8e40783071fdf0ce8a92e29d5914133647f)
# The main pin: a commit of the fork's main, cc3f70a3. Each Prax change the port needs is merged into the fork's main
# (FORK.md) and bumped here, as a pull request of its own, to that newer commit.
set(nexus_prax_url_main https://codeload.github.com/robotgamedevelopers/prax/tar.gz/da2c9c6d9657f318bb518b155cf22482a90382c7)
set(nexus_prax_sha256_main 923b93955fd90d16ed3bfd6979b92487d8fd6af0b3f0964212f7f99afb451a4f)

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

    # Libraries that moved: the kit and the terminal left lib/studio (#161) for lib/components/kit
    # (prax::components_kit, which links the icons, prax::icons, publicly) and lib/terminal (prax::terminal). nexus's
    # targets link them by their fork names, and at this pin each name stands for the library it became, so a target is
    # written once for both pins. Same headers (pr/kit*.h, pr/terminal.h); the API changes they bring are in
    # src/prax_compat.h. The terminal's also links the shaper's selector (prax::text_select): upstream's terminal takes
    # a shaper its caller makes (prax_compat.h praxTerminalCreate), where the fork's made its own. The flip (the plan's
    # N8) renames the links and deletes these.
    foreach(moved "studio_kit:components_kit" "studio_terminal:terminal,text_select")
        string(REPLACE ":" ";" moved "${moved}")
        list(GET moved 0 old_name)
        list(GET moved 1 new_names)
        string(REPLACE "," ";" new_names "${new_names}")
        list(TRANSFORM new_names PREPEND "prax::")
        if(NOT TARGET prax::${old_name})
            add_library(nexus_prax_moved_${old_name} INTERFACE)
            target_link_libraries(nexus_prax_moved_${old_name} INTERFACE ${new_names})
            add_library(prax::${old_name} ALIAS nexus_prax_moved_${old_name})
        endif()
    endforeach()

    # Libraries upstream deleted that nexus still links until the port's slices replace them: the studio app and window
    # (#131), and the QuickJS script engine and its binds (#140, #141). Each is an empty stand-in here, so the configure
    # goes through and each target that still needs one fails in its own compile (its headers are gone) rather than the
    # whole configure failing: the prax-upstream job's per-target table then says which targets compile. The fork pin
    # has the real libraries.
    foreach(gone studio_app html_quickjs svg_quickjs url_quickjs)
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
