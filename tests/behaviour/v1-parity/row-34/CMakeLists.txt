# v1 parity, PORTS row 34: Load (Command-L, /load) and the archive question, against v2's S3 window views and A9 bus.
# Expected to fail until the row is ported (tests/fixtures/v1-parity/row-34/README.md); labelled so CI can hold it
# apart from the gate until then. Needs the unified v2 tree: nexus_game_views (scripts/views) and nexus_app_bus (app/bus).
if(TARGET nexus_game_views AND TARGET nexus_app_bus AND TARGET nexus_app_window)
    if(MSVC)
        set(row34_warnings /W4 /WX /permissive- /utf-8)
    else()
        set(row34_warnings -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_executable(v1_parity_row34_test row34_load_archive_test.cpp)
    target_link_libraries(v1_parity_row34_test PRIVATE nexus_game_views nexus_app_bus nexus_app_window)
    target_compile_options(v1_parity_row34_test PRIVATE ${row34_warnings})
    set(row34_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
    target_include_directories(v1_parity_row34_test PRIVATE "${row34_root}/core")
    target_compile_definitions(v1_parity_row34_test PRIVATE NEXUS_ROW34_REPO_ROOT="${row34_root}")
    add_test(NAME v1_parity_row34_load_archive
             COMMAND $<TARGET_FILE:v1_parity_row34_test> --root "${row34_root}")
    set_tests_properties(v1_parity_row34_load_archive PROPERTIES TIMEOUT 60 LABELS "v1-parity;v1-parity-pending")
endif()
