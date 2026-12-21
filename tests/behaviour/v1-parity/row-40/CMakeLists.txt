# PORTS row 40 uses the native window implementation and the v1 fixture data.
add_executable(v1_parity_row40_narrow_header narrow_header_test.cpp)
target_link_libraries(v1_parity_row40_narrow_header PRIVATE nexus_app_window)
target_compile_features(v1_parity_row40_narrow_header PRIVATE cxx_std_17)
add_test(NAME v1_parity_row40_narrow_header
         COMMAND v1_parity_row40_narrow_header ${CMAKE_CURRENT_SOURCE_DIR}/../../../fixtures/v1-parity/row-40)
