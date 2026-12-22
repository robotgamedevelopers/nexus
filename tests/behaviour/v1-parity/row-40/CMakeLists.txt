# v1 parity, PORTS row 40: add_subdirectory() this from a tree that already has the nexus_app_window target
# (app/window). Not wired into any existing CMakeLists: this card writes only tests/behaviour/v1-parity/row-40 and
# tests/fixtures/v1-parity/row-40. Expected to FAIL on v2 today (see /Volumes/nova/ai/rowan/working/v2w/row-40.md).
add_executable(v1_parity_row40_narrow_header narrow_header_test.cpp)
target_link_libraries(v1_parity_row40_narrow_header PRIVATE nexus_app_window)
target_compile_features(v1_parity_row40_narrow_header PRIVATE cxx_std_17)
add_test(NAME v1_parity_row40_narrow_header
         COMMAND v1_parity_row40_narrow_header ${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-40)
set_tests_properties(v1_parity_row40_narrow_header PROPERTIES LABELS "v1-parity;v1-parity-expected-fail")
