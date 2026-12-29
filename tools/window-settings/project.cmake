# Added to v1.0.80's own configure by record.sh (CMAKE_PROJECT_nexus_INCLUDE): once its targets are there, one more.
set(window_settings_dir "${CMAKE_CURRENT_LIST_DIR}")
function(window_settings_target)
    add_executable(window_settings_answers "${window_settings_dir}/answers.cpp")
    target_link_libraries(window_settings_answers PRIVATE nexus_view)
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL window_settings_target)
