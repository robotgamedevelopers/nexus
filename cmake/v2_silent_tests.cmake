# NEXUS_SILENT=1 on every test v2 registers, as v1's tests have it (cmake/test_env.cmake): no window a test starts plays a
# sound on the machine it runs on (app/window_audio/ui_audio_output.h systemUiAudio). Included last, once every test is
# registered; app_window_audio_output_test fails without it.
function(nexus_silence_tests dir)
    get_property(tests DIRECTORY "${dir}" PROPERTY TESTS)
    foreach(test IN LISTS tests)
        set_property(TEST "${test}" DIRECTORY "${dir}" APPEND PROPERTY ENVIRONMENT "NEXUS_SILENT=1")
    endforeach()
    get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(sub IN LISTS subdirs)
        nexus_silence_tests("${sub}")
    endforeach()
endfunction()
nexus_silence_tests("${CMAKE_CURRENT_SOURCE_DIR}")
