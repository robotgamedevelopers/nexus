add_executable(app_bus_soak soak.cpp)
target_link_libraries(app_bus_soak PRIVATE nexus_app_engine)
target_include_directories(app_bus_soak PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../core)
target_compile_options(app_bus_soak PRIVATE ${app_warnings})
add_test(NAME app_bus_soak_smoke
         COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/run.sh smoke $<TARGET_FILE:app_bus_soak>)
set_tests_properties(app_bus_soak_smoke PROPERTIES LABELS functional TIMEOUT 120)
