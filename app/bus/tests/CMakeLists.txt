add_executable(app_bus_test bus_test.cpp)
target_link_libraries(app_bus_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_test COMMAND app_bus_test)
set_tests_properties(app_bus_test PROPERTIES LABELS unit)

add_executable(app_bus_walk bus_walk.cpp walk.h)
target_link_libraries(app_bus_walk PRIVATE nexus_app_bus)
target_compile_options(app_bus_walk PRIVATE ${app_bus_warnings})
