# v1 parity, PORTS row 42 (#1894): per-dashboard profiles. Not wired into the root build by this card; to run it, add
#   add_subdirectory(tests/behaviour/v1-parity/row-42)
# after scripts/ and app/ are added (it needs the nexus_game_views and nexus_app_migration targets).
if(TARGET nexus_game_views AND TARGET nexus_app_migration)
    add_executable(row42_dashboard_profiles_test row42_dashboard_profiles_test.cpp)
    set_target_properties(row42_dashboard_profiles_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    target_link_libraries(row42_dashboard_profiles_test PRIVATE nexus_game_views nexus_app_migration)
    add_test(NAME v1_parity_row42_dashboard_profiles
             COMMAND $<TARGET_FILE:row42_dashboard_profiles_test> --root "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
    set_tests_properties(v1_parity_row42_dashboard_profiles PROPERTIES TIMEOUT 60 LABELS "v1-parity;v1-parity-expected-fail")
else()
    message(FATAL_ERROR "v1-parity row-42: nexus_game_views and nexus_app_migration are required")
endif()
