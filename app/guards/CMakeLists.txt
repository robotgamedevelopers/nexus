# The admin AI's two shell guards (app/guards): an ssh that does not name its own key, and a kill that would end
# nexus's own processes, are refused before the command runs (v1.0.80 drivers/claude/src/ssh-identity.ts and
# nexus-kill.ts). The decision is C++ here; its words are scripts/policy/admin_guards.star.
# Built inside the unified engine (app/CMakeLists.txt), beside nexus_app_broker, whose JSON reader it uses.

add_library(nexus_app_guards STATIC
    shell_words.h
    shell_words.cpp
    roots.h
    roots.cpp
    ssh_identity.h
    ssh_identity.cpp
    nexus_kill.h
    nexus_kill.cpp
    judge.h
    judge.cpp
    proc_table.h
    proc_table.cpp)
target_include_directories(nexus_app_guards PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_guards PUBLIC nexus_app_broker)
target_compile_options(nexus_app_guards PRIVATE ${app_warnings})

if(NEXUS_APP_TESTS)
    # Every case of v1's own tests for both guards, and the shell forms a text reader gets wrong. Unit: no file,
    # process, clock or network; each test runs in its own directory.
    add_executable(guards_test tests/guards_test.cpp)
    target_link_libraries(guards_test PRIVATE nexus_app_guards)
    target_include_directories(guards_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(guards_test PRIVATE ${app_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/guards_test)
    add_test(NAME app_guards_test COMMAND guards_test WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/guards_test)
    set_tests_properties(app_guards_test PROPERTIES TIMEOUT 60)

    # The root rule against v1's own corpus, by spelling alone.
    add_executable(guards_roots_test tests/roots_test.cpp)
    target_link_libraries(guards_roots_test PRIVATE nexus_app_guards)
    target_compile_options(guards_roots_test PRIVATE ${app_warnings})
    target_compile_definitions(guards_roots_test PRIVATE
        NEXUS_ROOT_CORPUS="${CMAKE_CURRENT_SOURCE_DIR}/../../tests/wall/root-commands.txt")
    add_test(NAME app_guards_roots_test COMMAND guards_roots_test)
    set_tests_properties(app_guards_roots_test PROPERTIES LABELS unit TIMEOUT 60)

    # The process table read natively (proc_table.h): functional, it reads this machine's own processes.
    add_executable(guards_proc_table_test tests/proc_table_test.cpp)
    target_link_libraries(guards_proc_table_test PRIVATE nexus_app_guards)
    target_include_directories(guards_proc_table_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(guards_proc_table_test PRIVATE ${app_warnings})
    add_test(NAME app_guards_proc_table_test COMMAND guards_proc_table_test)
    set_tests_properties(app_guards_proc_table_test PROPERTIES LABELS functional TIMEOUT 60)

    # The decisions through their Starlark words: v1's own expectations of each sentence, end to end.
    add_executable(guards_words_test tests/guards_words_test.cpp)
    target_link_libraries(guards_words_test PRIVATE nexus_app_guards nexus_app_starlark)
    target_include_directories(guards_words_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(guards_words_test PRIVATE ${app_warnings})
    target_compile_definitions(guards_words_test PRIVATE
        NEXUS_ADMIN_GUARDS_STAR="${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/policy/admin_guards.star")
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/guards_words_test)
    add_test(NAME app_guards_words_test COMMAND guards_words_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/guards_words_test)
    set_tests_properties(app_guards_words_test PROPERTIES TIMEOUT 60)
endif()
