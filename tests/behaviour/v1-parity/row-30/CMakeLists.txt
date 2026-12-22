# v1 parity, PORTS row 30: the UI comes from the server (#1701, #1703, #1707). row30_test.cpp says what it drives and
# the port contract it binds to; tests/fixtures/v1-parity/row-30/README.md cites v1's source for every case.
# Not wired in yet: the parent wiring is outside this card's paths (see the row-30 report, "for Stella"). Expected to
# fail on v2 today (A10 has no UI bundle); label v1-parity so it can be run on its own.
if(TARGET nexus_app_sync AND TARGET nexus_game_views)
    add_executable(v1_parity_row30 row30_test.cpp)
    target_link_libraries(v1_parity_row30 PRIVATE nexus_app_sync nexus_game_views)
    add_test(NAME v1_parity_row30
        COMMAND v1_parity_row30 ${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-30)
    set_tests_properties(v1_parity_row30 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail" TIMEOUT 60)
else()
    message(FATAL_ERROR "v1-parity row-30: nexus_app_sync and nexus_game_views are required")
endif()
