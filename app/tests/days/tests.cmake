# One server and five real child processes speaking scripted harness protocols.
# The first five seeds rotate every role through every harness. The wider nightly
# set repeats them and shuffles the rest. Cap concurrent days on large runners.
find_program(NEXUS_DESKTOP_FIXTURE_PYTHON NAMES python3 REQUIRED)
add_executable(app_engine_days_test tests/days/day_sim.cpp)
target_link_libraries(app_engine_days_test PRIVATE nexus_app_engine nexus_app_window_prax)
target_compile_options(app_engine_days_test PRIVATE ${app_warnings})
if(TARGET app_engine_account_switch_test)
    target_compile_definitions(app_engine_days_test PRIVATE DAY_ACCOUNT_HOMES=1)
endif()

include(tests/days/friends.cmake)

function(nexus_desktop_day name)
    add_test(NAME app_engine_days_${name} COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/days/run.py" "$<TARGET_FILE:app_engine_days_test>"
             "${CMAKE_CURRENT_SOURCE_DIR}/.." ${ARGN})
endfunction()

include(tests/days/ask.cmake)

foreach(seed RANGE 1 5)
    nexus_desktop_day(pr_${seed} ${seed})
    set_tests_properties(app_engine_days_pr_${seed} PROPERTIES LABELS "functional;e2e" TIMEOUT 60)
endforeach()
include(tests/days/jobs.cmake)

foreach(shard RANGE 1 8)
    set(seeds)
    foreach(seed RANGE ${shard} 80 8)
        list(APPEND seeds ${seed})
    endforeach()
    nexus_desktop_day(nightly_${shard} ${seeds})
    set_tests_properties(app_engine_days_nightly_${shard} PROPERTIES LABELS "functional;e2e;nightly" TIMEOUT 0)
endforeach()
unset(seeds)

foreach(picture IN ITEMS 301 302 303 304 305 306)
    add_test(NAME app_engine_day_picture_${picture} COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/days/pictures.py" "$<TARGET_FILE:app_engine_days_test>"
             "${CMAKE_CURRENT_SOURCE_DIR}/.." ${picture})
    set_tests_properties(app_engine_day_picture_${picture} PROPERTIES LABELS "functional;e2e" TIMEOUT 60)
endforeach()
foreach(trial IN ITEMS 101 102 103 104 105 106 107 108 109 110 111 112 113 114 115 116 117 118 119 120 121 122 123 124 125 126 127 128 129 130 200)
    add_test(NAME app_engine_day_limit_${trial} COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/days/limit_run.py" "$<TARGET_FILE:app_engine_days_test>"
             "${CMAKE_CURRENT_SOURCE_DIR}/.." ${trial})
    set_tests_properties(app_engine_day_limit_${trial} PROPERTIES LABELS "functional;e2e" TIMEOUT 180)
endforeach()

# Protocol comparison against the recorded v1.0.80 tool surface.
add_executable(app_tool_day tests/days/day_sim.cpp)
target_link_libraries(app_tool_day PRIVATE nexus_app_engine nexus_app_window_prax)
target_compile_options(app_tool_day PRIVATE ${app_warnings})
target_compile_definitions(app_tool_day PRIVATE TOOL_DAY=1 DAY_ACCOUNT_HOMES=1)
foreach(mode IN ITEMS control basic)
    foreach(seed RANGE 1 5)
        add_test(NAME app_tool_day_${mode}_${seed} COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/days/tool_day.py" "$<TARGET_FILE:app_tool_day>"
                 "${CMAKE_CURRENT_SOURCE_DIR}/.." ${seed} ${mode})
        set_tests_properties(app_tool_day_${mode}_${seed} PROPERTIES LABELS "functional;e2e" TIMEOUT 120)
    endforeach()
endforeach()
# The frozen first morning. Both engine launches and the CLI run under a temporary HOME.
add_executable(app_morning tests/days/morning2624/day_sim.cpp)
target_link_libraries(app_morning PRIVATE nexus_app_engine nexus_app_window_prax)
target_compile_options(app_morning PRIVATE ${app_warnings})
target_compile_definitions(app_morning PRIVATE MORNING=1 DAY_ACCOUNT_HOMES=1)
add_dependencies(app_morning nexus-engine)
foreach(seed RANGE 1 5)
    add_test(NAME app_morning_${seed} COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I
             "${CMAKE_CURRENT_SOURCE_DIR}/tests/days/morning2624/morning.py" "$<TARGET_FILE:app_morning>"
             "${CMAKE_CURRENT_SOURCE_DIR}/.." "$<TARGET_FILE:nexus-engine>" ${seed})
    set_tests_properties(app_morning_${seed} PROPERTIES LABELS "functional;e2e" TIMEOUT 180)
    # An archived session picked in the morning, and typed to (winter.inc, paired.inc).
    foreach(mode IN ITEMS held bare live settled twice stale later running listed again change)
        add_test(NAME app_morning_${mode}_${seed} COMMAND "${NEXUS_DESKTOP_FIXTURE_PYTHON}" -I
                 "${CMAKE_CURRENT_SOURCE_DIR}/tests/days/morning2624/morning.py" "$<TARGET_FILE:app_morning>"
                 "${CMAKE_CURRENT_SOURCE_DIR}/.." "$<TARGET_FILE:nexus-engine>" ${seed})
        set_tests_properties(app_morning_${mode}_${seed} PROPERTIES LABELS "functional;e2e" TIMEOUT 180
                             ENVIRONMENT "MORNING_ARCHIVE=${mode}")
    endforeach()
endforeach()
target_include_directories(app_morning PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/days")
