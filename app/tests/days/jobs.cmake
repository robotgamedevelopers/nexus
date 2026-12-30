add_executable(app_engine_days_jobs_test tests/days/jobs.cpp)
target_link_libraries(app_engine_days_jobs_test PRIVATE nexus_app_engine nexus_app_window_prax)
target_compile_options(app_engine_days_jobs_test PRIVATE ${app_warnings})
foreach(scene IN ITEMS wait restart tabs stop reopen ends lost)
    add_test(NAME app_engine_days_job_${scene}
             COMMAND app_engine_days_jobs_test "${CMAKE_CURRENT_SOURCE_DIR}/.." ${scene})
    set_tests_properties(app_engine_days_job_${scene} PROPERTIES LABELS "functional;e2e" TIMEOUT 60)
endforeach()
