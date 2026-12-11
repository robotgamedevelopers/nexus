if(MSVC)
    set(views_test_warnings /W4 /WX /permissive- /utf-8)
else()
    set(views_test_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

set(NEXUS_VIEWS_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")

set(NEXUS_VIEWS_GEN_BINDINGS_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/../../../app/window/cmake/gen_bindings_fallback.cmake")
set(NEXUS_VIEWS_BINDINGS_STAR "${CMAKE_CURRENT_SOURCE_DIR}/../bindings.star")
set(NEXUS_VIEWS_GEN_BINDINGS_HDR "${CMAKE_CURRENT_BINARY_DIR}/generated_bindings_fallback.h")
if(EXISTS "${NEXUS_VIEWS_GEN_BINDINGS_SCRIPT}")
    add_custom_command(
        OUTPUT "${NEXUS_VIEWS_GEN_BINDINGS_HDR}"
        COMMAND "${CMAKE_COMMAND}"
            "-DBINDINGS_STAR=${NEXUS_VIEWS_BINDINGS_STAR}"
            "-DOUT_HEADER=${NEXUS_VIEWS_GEN_BINDINGS_HDR}"
            -P "${NEXUS_VIEWS_GEN_BINDINGS_SCRIPT}"
        DEPENDS "${NEXUS_VIEWS_BINDINGS_STAR}" "${NEXUS_VIEWS_GEN_BINDINGS_SCRIPT}"
        COMMENT "Generating generated_bindings_fallback.h for game_views_unit parity check"
        VERBATIM)
    set(views_gen_bindings_sources "${NEXUS_VIEWS_GEN_BINDINGS_HDR}")
    set(views_have_gen_bindings 1)
else()
    set(views_gen_bindings_sources "")
    set(views_have_gen_bindings 0)
endif()

if(NEXUS_VIEWS_TESTS)
    add_executable(nexus_game_views_test views_test.cpp ${views_gen_bindings_sources})
    target_include_directories(nexus_game_views_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(nexus_game_views_test PRIVATE
        NEXUS_HAVE_GENERATED_BINDINGS_FALLBACK=${views_have_gen_bindings})
    target_link_libraries(nexus_game_views_test PRIVATE nexus_game_views)
    target_compile_options(nexus_game_views_test PRIVATE ${views_test_warnings})
    add_test(NAME game_views_unit
             COMMAND $<TARGET_FILE:nexus_game_views_test> --root "${NEXUS_VIEWS_REPO_ROOT}")
    set_tests_properties(game_views_unit PROPERTIES TIMEOUT 60)

    add_executable(nexus_game_views_bench views_bench.cpp)
    target_link_libraries(nexus_game_views_bench PRIVATE nexus_game_views)
    target_compile_options(nexus_game_views_bench PRIVATE ${views_test_warnings})
    add_test(NAME game_views_reload_bench
             COMMAND $<TARGET_FILE:nexus_game_views_bench> --root "${NEXUS_VIEWS_REPO_ROOT}" --iters 25)
    set_tests_properties(game_views_reload_bench PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

add_executable(nexus_game_views_walk views_walk.cpp)
target_link_libraries(nexus_game_views_walk PRIVATE nexus_game_views)
target_compile_options(nexus_game_views_walk PRIVATE ${views_test_warnings})

add_executable(nexus_sprint_dash_walk sprint_dash_walk.cpp)
target_link_libraries(nexus_sprint_dash_walk PRIVATE nexus_game_views)
target_compile_options(nexus_sprint_dash_walk PRIVATE ${views_test_warnings})
