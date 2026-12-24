# The Prax window (roadmap row 4.3): v1.0.80's window, which is drawn with Prax, carried into v2. The engine's half is
# here: it declares the kit tree the game describes (scripts/views/window_tabs.star) through Prax's kit, one kit call a
# node, and draws it. Every word, size, colour and choice is the game's (docs/ui-customization.md).
#
# Prax is fetched at the pin v1 uses (cmake/prax.cmake: the fork robotgamedevelopers/prax, by commit and SHA-256), into
# this configure, for this layer only: core links no Prax (core/CMakeLists.txt), and neither does the application
# runtime (app/cmake/app_inputs.cmake). The window child draws offscreen into the surface core presents, so Prax's own
# window, Vulkan and X11 or Wayland backends are left out; fonts are the system's (fontconfig on Linux, CoreText on
# macOS).

# Prax runs on macOS 26 or newer (its CMakeLists.txt refuses an older deployment target), as v1's window always has (v1's
# CMakeLists.txt: CMAKE_OSX_DEPLOYMENT_TARGET 26.0). The rest of v2 keeps its own floor (13.0, CMakeLists.txt); only
# this directory, Prax's and what is built from them (the Prax window layer, and the window role's module, which v2's
# application module loads only on a Mac that can run it) take 26.0.
if(APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0)
endif()

if(NOT TARGET prax::studio_kit)
    set(PR_CHARSET_LEGACY OFF CACHE BOOL "" FORCE)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(PR_APP_X11 OFF CACHE BOOL "lib/app's X11 backend (never: core owns the window)" FORCE)
        set(PR_APP_WAYLAND OFF CACHE BOOL "lib/app's Wayland backend (never: core owns the window)" FORCE)
        set(PR_GPU_VULKAN OFF CACHE BOOL "lib/gpu's Vulkan backend (the window child draws on the CPU on Linux)" FORCE)
        set(PR_FONT_FONTCONFIG ON CACHE BOOL "lib/font's fontconfig backend: the system's fonts" FORCE)
    endif()
    include(FetchContent)
    include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/prax.cmake)
endif()

if(MSVC)
    set(window_prax_warnings /W4 /WX /permissive- /utf-8)
else()
    set(window_prax_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

# The Prax side: C++20, as Prax's headers are. Its header has no Prax in it, so C++17 code holds a PraxWindow.
# The painter (prax_painter.h) is what the window engine holds (app/engine/window_painter.h): only the window child's
# application module links this layer (app/CMakeLists.txt, app_window_prax_module_checks).
# One file pair a kind of node under elements/, and its line in elements/registry.cpp (elements/element.h).
add_library(nexus_app_window_prax STATIC prax_window.h prax_window.cpp prax_painter.h prax_painter.cpp
    input_events.h input_events.cpp
    elements/element.h elements/element.cpp
    elements/registry.cpp
    elements/kit_names.h
    elements/place.h elements/place.cpp
    elements/box.h elements/box.cpp
    elements/label.h elements/label.cpp
    elements/controls.h elements/controls.cpp
    elements/tab_strip.h elements/tab_strip.cpp
    elements/legacy.h elements/legacy.cpp)
# app/sync, app/store and core are here for their types alone (WindowFacts answers with them): nothing of theirs is
# linked, so the window module holds no second copy of the engine.
target_include_directories(nexus_app_window_prax PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../..
    ${CMAKE_CURRENT_SOURCE_DIR}/../../core ${CMAKE_CURRENT_SOURCE_DIR}/../starlark ${CMAKE_CURRENT_SOURCE_DIR}/../sync
    ${CMAKE_CURRENT_SOURCE_DIR}/../store)
set_target_properties(nexus_app_window_prax PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(nexus_app_window_prax PRIVATE ${window_prax_warnings})
if(APPLE)
    # The frame on the GPU (gpu_frame.h): Prax's Metal renderer into the surface core shows.
    target_sources(nexus_app_window_prax PRIVATE gpu_frame.h gpu_frame.mm)
    # A field left out of a designated initializer is Prax's zero, as its headers mean it: some clangs warn of each.
    set_source_files_properties(gpu_frame.mm tests/gpu_frame_test.mm PROPERTIES LANGUAGE OBJCXX
        COMPILE_OPTIONS "-fobjc-arc;-Wno-missing-field-initializers")
    set_target_properties(nexus_app_window_prax PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON OBJCXX_EXTENSIONS OFF)
    target_link_libraries(nexus_app_window_prax PRIVATE "-framework Metal" "-framework IOSurface")
endif()
target_link_libraries(nexus_app_window_prax PRIVATE
    prax::studio_kit prax::ui prax::layout prax::text prax::text_select prax::font prax::font_select
    prax::draw prax::draw_select prax::gpu prax::gpu_select prax::app prax::texture prax::image prax::image_select
    prax::compress prax::compress_select prax::svg prax::core_cpp)
# Prax builds Release with LTO (its CMakeLists.txt), so its static libraries hold LLVM bitcode, which GNU ld cannot read:
# on Linux, what links this layer links with lld, as v1's Linux window did (CMakeLists.txt, "Clang on Linux links with
# lld").
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    find_program(NEXUS_WINDOW_PRAX_LLD NAMES ld.lld REQUIRED)
    target_link_options(nexus_app_window_prax INTERFACE -fuse-ld=lld)
endif()
if(NEXUS_PRAX_PIN STREQUAL "main")
    target_compile_definitions(nexus_app_window_prax PRIVATE NEXUS_PRAX_UPSTREAM=1)
endif()

# The window calls Prax: the layer's own objects name Prax's frame, kit and renderer entry points as undefined, to be
# linked from Prax. A window that stopped drawing through Prax (a hand-drawn path put back) fails this by name.
add_test(NAME app_window_prax_calls_prax
    COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DARCHIVE=$<TARGET_FILE:nexus_app_window_prax>
            "-DSYMBOLS=prUiFrame;prKitPanel;prKitTabStrip;prKitTab;prKitLabel;prKitSetTheme;prLayoutCompositorPlay;prDrawRendererRenderPixels"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/calls_prax_check.cmake)
set_tests_properties(app_window_prax_calls_prax PROPERTIES LABELS "unit;check" TIMEOUT 30)
# Its reversed witness: the same check over a Prax entry point the layer does not call must fail, or the check passes
# whatever the archive holds.
add_test(NAME app_window_prax_calls_prax_refuses
    COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM} -DARCHIVE=$<TARGET_FILE:nexus_app_window_prax>
            "-DSYMBOLS=prUiFrame;prKitTimeline"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/calls_prax_check.cmake)
set_tests_properties(app_window_prax_calls_prax_refuses PROPERTIES LABELS "unit;check" TIMEOUT 30
    PASS_REGULAR_EXPRESSION "no longer calls Prax's prKitTimeline")

if(NEXUS_APP_TESTS)
    add_executable(app_window_prax_test tests/prax_window_test.cpp)
    target_link_libraries(app_window_prax_test PRIVATE nexus_app_window_prax nexus_app_starlark prax::app)
    target_compile_options(app_window_prax_test PRIVATE ${window_prax_warnings})
    target_compile_definitions(app_window_prax_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../..")
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_prax_test)
    add_test(NAME app_window_prax_test COMMAND app_window_prax_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_prax_test)
    set_tests_properties(app_window_prax_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
    if(APPLE)
        # functional: this Mac's Metal device.
        add_executable(app_window_prax_gpu_test tests/gpu_frame_test.mm)
        set_target_properties(app_window_prax_gpu_test PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
        target_link_libraries(app_window_prax_gpu_test PRIVATE nexus_app_window_prax nexus_app_bridge
            prax::draw prax::draw_select prax::gpu prax::gpu_select "-framework IOSurface")
        target_compile_options(app_window_prax_gpu_test PRIVATE ${window_prax_warnings})
        add_test(NAME app_window_prax_gpu_test COMMAND app_window_prax_gpu_test)
        set_tests_properties(app_window_prax_gpu_test PROPERTIES LABELS functional TIMEOUT 60)
        set_source_files_properties(tests/gpu_frame_bench.mm PROPERTIES LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
        add_executable(app_window_prax_gpu_bench tests/gpu_frame_bench.mm)
        set_target_properties(app_window_prax_gpu_bench PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED ON)
        target_link_libraries(app_window_prax_gpu_bench PRIVATE nexus_app_window_prax nexus_app_bridge)
        target_compile_options(app_window_prax_gpu_bench PRIVATE ${window_prax_warnings})
        add_test(NAME app_window_prax_gpu_bench COMMAND app_window_prax_gpu_bench)
        # serial: it measures time.
        set_tests_properties(app_window_prax_gpu_bench PROPERTIES LABELS "functional;nightly" TIMEOUT 120 RUN_SERIAL ON)
    endif()
endif()

# application_window: the window role's own module (app/engine/window_module.h), the layer and Prax in one loadable
# module, built here so that it takes this directory's macOS 26. The application module records its SHA-256 and loads
# it in the window role only (app/CMakeLists.txt, engine/engine_entry.cpp).
add_library(application_window MODULE window_module.cpp)
target_link_libraries(application_window PRIVATE nexus_app_window_prax)
target_compile_options(application_window PRIVATE ${window_prax_warnings})
set_target_properties(application_window PROPERTIES
    PREFIX ""
    OUTPUT_NAME "application_window"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
if(APPLE)
    nexus_core_sign_program(application_window)
endif()
