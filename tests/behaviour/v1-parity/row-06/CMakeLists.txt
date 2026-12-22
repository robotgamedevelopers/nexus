# v1 parity, PORTS row 6 (PR #1733): one catalog-refresh rule across the five harnesses.
# Included from the root CMakeLists inside the UNIFIED (app/) block; see the README for the one-line hook.
# Expected to fail on v2 today (10/35 pass); labelled v1-parity so per-commit CI can leave it out until the port lands.
if(MSVC)
    set(v1_parity_row06_warnings /W4 /WX /permissive- /utf-8)
else()
    set(v1_parity_row06_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

add_executable(v1_parity_row06_test catalog_refresh_test.cpp)
target_link_libraries(v1_parity_row06_test PRIVATE nexus_app_drivers_base)
target_compile_options(v1_parity_row06_test PRIVATE ${v1_parity_row06_warnings})
target_compile_definitions(v1_parity_row06_test PRIVATE
    NEXUS_ROW06_FIXTURE="${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/row-06/catalog_cases.json")

add_test(NAME v1_parity_row06 COMMAND v1_parity_row06_test)
set_tests_properties(v1_parity_row06 PROPERTIES LABELS "v1-parity;unit;v1-parity-expected-fail" TIMEOUT 30)
