add_executable(app_engine_days_ask_test tests/days/ask_day.cpp)
target_link_libraries(app_engine_days_ask_test PRIVATE nexus_app_engine)
target_compile_options(app_engine_days_ask_test PRIVATE ${app_warnings})
foreach(scene IN ITEMS answer restart two_tabs cancel stop reopen)
    add_test(NAME app_engine_days_ask_${scene}
             COMMAND app_engine_days_ask_test "${CMAKE_CURRENT_SOURCE_DIR}/.." ${scene})
    add_test(NAME app_engine_days_ask_control_${scene}
             COMMAND app_engine_days_ask_test "${CMAKE_CURRENT_SOURCE_DIR}/.." ${scene} direct)
    set_tests_properties(app_engine_days_ask_${scene} app_engine_days_ask_control_${scene}
                         PROPERTIES LABELS "functional;e2e" TIMEOUT 60)
endforeach()
