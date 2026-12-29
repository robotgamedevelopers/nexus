add_executable(app_engine_days_friends_test tests/days/friends.cpp)
target_link_libraries(app_engine_days_friends_test PRIVATE nexus_app_engine)
target_compile_options(app_engine_days_friends_test PRIVATE ${app_warnings})
foreach(scene IN ITEMS ordinary restart tabs stop reopen job_and_outage)
    add_test(NAME app_engine_days_friends_${scene} COMMAND app_engine_days_friends_test
             "${CMAKE_CURRENT_SOURCE_DIR}/.." ${scene})
    set_tests_properties(app_engine_days_friends_${scene} PROPERTIES LABELS "functional;e2e" TIMEOUT 60)
endforeach()
