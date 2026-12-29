# Added to v1.0.80's own configure by record.sh (CMAKE_PROJECT_nexus_INCLUDE): once its targets are there, two more, the
# writer of the made-up states and the window that is driven.
set(window_reference_dir "${CMAKE_CURRENT_LIST_DIR}")
function(window_reference_target)
    add_executable(window_reference_states "${window_reference_dir}/states.cpp")
    target_link_libraries(window_reference_states PRIVATE nexus_sync)
    add_executable(window_reference_scene_states "${window_reference_dir}/scene_states.cpp")
    target_link_libraries(window_reference_scene_states PRIVATE nexus_sync)
    add_executable(window_reference_shot "${window_reference_dir}/shot.cpp" "${CMAKE_SOURCE_DIR}/src/offscreen.cpp"
        "${CMAKE_SOURCE_DIR}/src/state_window.cpp")
    target_include_directories(window_reference_shot PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(window_reference_shot PRIVATE nexus_frame prax::png prax::gpu_select prax::draw_select
        prax::image_select prax::compress_select)
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL window_reference_target)
