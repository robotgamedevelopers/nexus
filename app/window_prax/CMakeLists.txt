# The Prax window (roadmap row 4.3): v1.0.80's window, which is drawn with Prax, carried into v2. The engine's half is
# here: it declares the kit tree the game describes (scripts/views/window_tabs.star) through Prax's kit, one kit call a
# node, and draws it. Every word, size, colour and choice is the game's (docs/ui-customization.md).
#
# Prax is fetched at the pin v1 uses (cmake/prax.cmake: the fork robotgamedevelopers/prax, by commit and SHA-256), into
# this configure, for this layer only: core links no Prax (core/CMakeLists.txt), and neither does the application
# runtime (app/cmake/app_inputs.cmake). The window child draws offscreen into the surface core presents, so Prax's own
# window, Vulkan and X11 or Wayland backends are left out; fonts are the system's (fontconfig on Linux, CoreText on
# macOS).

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

# The sync side: plain C++17, as the engine is.
add_library(nexus_app_window_prax_state STATIC sync_state.h sync_state.cpp)
target_include_directories(nexus_app_window_prax_state PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../starlark)
target_link_libraries(nexus_app_window_prax_state PUBLIC nexus_app_store)
target_compile_options(nexus_app_window_prax_state PRIVATE ${window_prax_warnings})

# The Prax side: C++20, as Prax's headers are. Its header has no Prax in it, so C++17 code holds a PraxWindow.
add_library(nexus_app_window_prax STATIC prax_window.h prax_window.cpp)
target_include_directories(nexus_app_window_prax PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../starlark)
set_target_properties(nexus_app_window_prax PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(nexus_app_window_prax PRIVATE ${window_prax_warnings})
target_link_libraries(nexus_app_window_prax PRIVATE
    prax::studio_kit prax::ui prax::layout prax::text prax::text_select prax::font prax::font_select
    prax::draw prax::draw_select prax::gpu prax::gpu_select prax::app prax::core_cpp)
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
    target_link_libraries(app_window_prax_test PRIVATE nexus_app_window_prax nexus_app_window_prax_state
        nexus_app_starlark)
    target_compile_options(app_window_prax_test PRIVATE ${window_prax_warnings})
    target_compile_definitions(app_window_prax_test PRIVATE NEXUS_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../..")
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_prax_test)
    add_test(NAME app_window_prax_test COMMAND app_window_prax_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_window_prax_test)
    set_tests_properties(app_window_prax_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
endif()
