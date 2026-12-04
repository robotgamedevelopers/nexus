# Planted window tests (.github/tiers-selftest.sh): window_unit runs window_tool, window_shot runs the program named
# nexus. tier_pr_build_window makes window_tool and not nexus; tier_pr_build_window_program makes nexus.
add_test(NAME window_unit COMMAND ${CMAKE_COMMAND} -E true)
set_tests_properties(window_unit PROPERTIES LABELS unit NEXUS_NEEDS window_tool)
add_test(NAME window_shot COMMAND ${CMAKE_COMMAND} -E true)
set_tests_properties(window_shot PROPERTIES LABELS unit NEXUS_NEEDS nexus)
