# Added to v1.0.80's own configure by record.sh (CMAKE_PROJECT_nexus_INCLUDE): once its targets are there, one more, the
# writer of the made-up states.
set(window_reference_dir "${CMAKE_CURRENT_LIST_DIR}")
function(window_reference_target)
    add_executable(window_reference_states "${window_reference_dir}/states.cpp")
    target_link_libraries(window_reference_states PRIVATE nexus_sync)
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL window_reference_target)
