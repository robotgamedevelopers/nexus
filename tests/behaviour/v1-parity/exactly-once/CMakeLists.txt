# v1 parity, roadmap row 2.10 (t-sp-exactly-once): a message from another AI is given exactly once.
# Four clauses, each driven over v2's real DriverSessionManager and BusEngine on one A2 store over a MemFs that can
# fail a write or crash between two writes (exactly_once_test.cpp says how, case by case). v1.0.80's behaviour each
# case states is in tests/fixtures/v1-parity/exactly-once/README.md, with file and line.
# Expected to fail on v2 until the row's product change lands: labelled v1-parity-expected-fail, with today's passing
# count in ../expected-fail.tsv. WILL_FAIL is not set on purpose, so the gap shows.
add_executable(v1_parity_exactly_once_test exactly_once_test.cpp)
target_link_libraries(v1_parity_exactly_once_test PRIVATE nexus_app_engine)
target_compile_features(v1_parity_exactly_once_test PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(v1_parity_exactly_once_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(v1_parity_exactly_once_test PRIVATE -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()
add_test(NAME v1_parity_exactly_once COMMAND v1_parity_exactly_once_test)
set_tests_properties(v1_parity_exactly_once PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail" TIMEOUT 60)
