set(UI_KIT_PRELUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/prelude")

add_executable(nexus_ui_kit_test ui_kit_test.cpp)
target_link_libraries(nexus_ui_kit_test PRIVATE nexus_ui_kit)
target_compile_options(nexus_ui_kit_test PRIVATE ${ui_kit_warnings})
target_compile_definitions(nexus_ui_kit_test PRIVATE
    NEXUS_UI_KIT_PRELUDE_DIR="${UI_KIT_PRELUDE_DIR}")
add_test(NAME ui_kit_test COMMAND nexus_ui_kit_test)

add_executable(nexus_ui_kit_bench ui_kit_bench.cpp)
target_link_libraries(nexus_ui_kit_bench PRIVATE nexus_ui_kit)
target_compile_options(nexus_ui_kit_bench PRIVATE ${ui_kit_warnings})
target_compile_definitions(nexus_ui_kit_bench PRIVATE
    NEXUS_UI_KIT_PRELUDE_DIR="${UI_KIT_PRELUDE_DIR}")
add_test(NAME ui_kit_bench COMMAND nexus_ui_kit_bench)
# A wall-clock budget (median and p99 under 5 ms) is a performance report, not a per-commit correctness gate: label
# nightly, so per-commit CI (-LE '^nightly$') leaves it to the nightly, which runs it on every OS and reports it.
set_tests_properties(ui_kit_bench PROPERTIES RUN_SERIAL TRUE TIMEOUT 60 LABELS "perf;nightly")
if(NEXUS_TLC_UNCAPPED)
    set_tests_properties(ui_kit_bench PROPERTIES TIMEOUT 0)
endif()

add_executable(nexus_ui_kit_walk ui_kit_walk.cpp)
target_link_libraries(nexus_ui_kit_walk PRIVATE nexus_ui_kit)
target_compile_options(nexus_ui_kit_walk PRIVATE ${ui_kit_warnings})
target_compile_definitions(nexus_ui_kit_walk PRIVATE
    NEXUS_UI_KIT_PRELUDE_DIR="${UI_KIT_PRELUDE_DIR}")
