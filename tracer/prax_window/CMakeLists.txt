# The Prax window tracer (roadmap row 4.2; docs/design/audit-2026-12-22/10-prax-window-tracer.md). THROWAWAY: it
# proves that v1's view code can draw inside v2's application window process, and measures what that costs. What is
# kept is NOTES.md, not this code. Built only in the v1-legacy configure with -DNEXUS_PRAX_WINDOW_TRACER=ON:
#
#   cmake -S . -B build-v1 -G Ninja -DCMAKE_BUILD_TYPE=Release -DNEXUS_V1_LEGACY=ON -DNEXUS_PRAX_WINDOW_TRACER=ON
#   cmake --build build-v1 --target nexus_prax_window_tracer
#
# One dylib, loaded by v2's launcher (Nexus --window-dylib PATH) in the window child. Two worlds meet in it:
#   - v2's own sources (core's platform and interface, the application runtime, the store codec and window sync, the
#     macOS surface bridge), compiled here as they are, in a static library of their own with their own flags;
#   - v1's window (nexus_frame: FrameHost, View, Model over Prax), linked as the app links it.
if(NOT APPLE)
    message(FATAL_ERROR "the Prax window tracer runs on macOS only (the IOSurface bridge)")
endif()

get_filename_component(tracer_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

# v2's side, as v2 builds it: C++17 by default. NEXUS_TRACER_V2_STD=20 compiles it as v1's tree does, to see what breaks.
set(NEXUS_TRACER_V2_STD 17 CACHE STRING "The C++ standard v2's sources are compiled with inside the tracer")
add_library(nexus_prax_window_tracer_v2 STATIC
    ${tracer_repo}/core/platform/common.cpp
    ${tracer_repo}/core/platform/posix.cpp
    ${tracer_repo}/core/gen/CoreTable.cpp
    ${tracer_repo}/core/gen/NexuscoreView.cpp
    ${tracer_repo}/core/interface/interface.cpp
    ${tracer_repo}/app/runtime/runtime.cpp
    ${tracer_repo}/app/runtime/loader.cpp
    ${tracer_repo}/app/store/codec.cpp
    ${tracer_repo}/app/store/schema.cpp
    ${tracer_repo}/app/store/mem_fs.cpp
    ${tracer_repo}/app/store/posix_fs.cpp
    ${tracer_repo}/app/store/journal.cpp
    ${tracer_repo}/app/store/store.cpp
    ${tracer_repo}/app/sync/prompt_outbox.cpp
    ${tracer_repo}/app/sync/session_cursor.cpp
    ${tracer_repo}/app/sync/wire.cpp
    ${tracer_repo}/app/sync/server_sync.cpp
    ${tracer_repo}/app/sync/window_sync.cpp)
# (The first tracer also compiled app/application/surface_bridge_mac.mm here. The second uses a copy of it that hands
# out its IOSurfaces, gpu_bridge.mm, in the seam library below.)
set_target_properties(nexus_prax_window_tracer_v2 PROPERTIES
    CXX_STANDARD ${NEXUS_TRACER_V2_STD} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
    OBJCXX_STANDARD ${NEXUS_TRACER_V2_STD} OBJCXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden OBJCXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
# v2's own include roots, private: v1's src/ has store/ and sync/ directories of its own, and these must not shadow them.
target_include_directories(nexus_prax_window_tracer_v2 PRIVATE
    ${tracer_repo} ${tracer_repo}/core ${tracer_repo}/core/gen ${tracer_repo}/app
    ${tracer_repo}/app/store ${tracer_repo}/app/sync ${tracer_repo}/app/application)
# v2's warnings as v2 sets them (app_warnings, core_warnings), without -Werror: a warning here is a note, not a stop.
target_compile_options(nexus_prax_window_tracer_v2 PRIVATE -Wall -Wextra -Wpedantic -Wswitch-enum)
target_link_libraries(nexus_prax_window_tracer_v2 PUBLIC
    "-framework Foundation" "-framework IOSurface" "-framework CoreFoundation")

# The seam (v2_side.h) is plain C++ with no header of either world, so each side compiles against its own headers
# alone: v2_side.cpp with v2's, the rest with v1's and Prax's.
add_library(nexus_prax_window_tracer_seam STATIC v2_side.cpp gpu_bridge.mm)
set_target_properties(nexus_prax_window_tracer_seam PROPERTIES
    CXX_STANDARD ${NEXUS_TRACER_V2_STD} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON
    OBJCXX_STANDARD ${NEXUS_TRACER_V2_STD} OBJCXX_STANDARD_REQUIRED ON
    CXX_VISIBILITY_PRESET hidden OBJCXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
target_include_directories(nexus_prax_window_tracer_seam PRIVATE
    ${tracer_repo} ${tracer_repo}/core ${tracer_repo}/core/gen
    ${tracer_repo}/app/store ${tracer_repo}/app/sync ${tracer_repo}/app/application)
target_compile_options(nexus_prax_window_tracer_seam PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(nexus_prax_window_tracer_seam PUBLIC nexus_prax_window_tracer_v2)

add_library(nexus_prax_window_tracer SHARED
    entry.cpp
    prax_window.cpp
    v2_link_port.cpp
    input_map.cpp
    gpu_target.mm                          # the second tracer: a Metal texture over the slot's IOSurface
    ${tracer_repo}/src/offscreen.cpp)      # writePng, as `nexus --screenshot` writes one
target_include_directories(nexus_prax_window_tracer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_prax_window_tracer PRIVATE ${NEXUS_WARNINGS})
set_target_properties(nexus_prax_window_tracer PROPERTIES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
    PREFIX "" OUTPUT_NAME "prax_window_tracer")
# As the app links its window and its offscreen frame (the `nexus` target), and the frame-budget test its memory device.
target_link_libraries(nexus_prax_window_tracer PRIVATE
    nexus_prax_window_tracer_seam
    nexus_frame nexus_view nexus_policy nexus_sync nexus_hitch
    prax::png prax::gpu prax::gpu_select prax::draw prax::draw_select prax::image_select prax::compress_select
    prax::font_select prax::text_select)
target_link_libraries(nexus_prax_window_tracer PRIVATE "-framework CoreText" "-framework CoreFoundation"
    "-framework Metal" "-framework IOSurface")
if(TARGET prax::gpu_memory)
    target_link_libraries(nexus_prax_window_tracer PRIVATE prax::gpu_memory)
endif()
