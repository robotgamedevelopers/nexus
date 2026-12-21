# v1 parity, PORTS row 6 (PR #1733): one catalog-refresh rule across the five harnesses.
# The parity suite adds this directory when nexus_app_drivers_base is available.
if(MSVC)
    set(v1_parity_row06_warnings /W4 /WX /permissive- /utf-8)
else()
    set(v1_parity_row06_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

add_executable(v1_parity_row06_test catalog_refresh_test.cpp)
target_link_libraries(v1_parity_row06_test PRIVATE nexus_app_drivers_base)
target_compile_options(v1_parity_row06_test PRIVATE ${v1_parity_row06_warnings})
set(row06_fixture "${PROJECT_SOURCE_DIR}/tests/fixtures/v1-parity/row-06/catalog_cases.json")
target_compile_definitions(v1_parity_row06_test PRIVATE NEXUS_ROW06_FIXTURE="${row06_fixture}")

add_test(NAME v1_parity_row06 COMMAND v1_parity_row06_test "${row06_fixture}")
set_tests_properties(v1_parity_row06 PROPERTIES
    REQUIRED_FILES "${row06_fixture}" LABELS "v1-parity;unit" TIMEOUT 30)
