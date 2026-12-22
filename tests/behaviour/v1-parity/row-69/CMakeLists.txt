# v1 parity, PORTS row 69: the walled macOS profile's Mach-lookup floor (fixture: tests/fixtures/v1-parity/row-69).
# Needs the nexus_app_wall library (app/wall). Not wired into the tree from here: the including CMakeLists adds
#   if(TARGET nexus_app_wall) add_subdirectory(${PROJECT_SOURCE_DIR}/tests/behaviour/v1-parity/row-69 v1_parity_row_69) endif()
if(TARGET nexus_app_wall)
    add_executable(v1_parity_row_69_test row69_darwin_profile_test.cpp)
    target_link_libraries(v1_parity_row_69_test PRIVATE nexus_app_wall)
    target_compile_definitions(v1_parity_row_69_test PRIVATE
        NEXUS_ROW69_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-69")
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run)
    add_test(NAME v1_parity_row_69 COMMAND v1_parity_row_69_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run)
    set_tests_properties(v1_parity_row_69 PROPERTIES TIMEOUT 60 LABELS "v1-parity;v1-parity-expected-fail")
else()
    message(FATAL_ERROR "v1-parity row-69: nexus_app_wall is required")
endif()
