# The terminals' emulator (vterm_module.h). Prax is fetched by app/window_prax, whose C++20 and macOS 26 this directory
# takes too; a Mac or a Linux without them cannot load the module, and a terminal there says why.
if(APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0)
endif()
add_library(nexus_terminal_vterm MODULE vterm_screen.cpp)
target_link_libraries(nexus_terminal_vterm PRIVATE prax::vterm)
target_compile_options(nexus_terminal_vterm PRIVATE -Wall -Wextra -Wpedantic -Werror)
set_target_properties(nexus_terminal_vterm PROPERTIES
    PREFIX ""
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # As app/window_prax: Prax's static libraries hold LLVM bitcode, which GNU ld cannot read.
    target_link_options(nexus_terminal_vterm PRIVATE -fuse-ld=lld -Wl,--gc-sections)
endif()
if(APPLE)
    nexus_core_sign_program(nexus_terminal_vterm)
endif()

# The module at a path the assembler's .incbin and the build both know (OBJECT_DEPENDS takes no generator expression).
set(terminal_module "${CMAKE_CURRENT_BINARY_DIR}/embedded/nexus_terminal_vterm.module")
add_custom_command(OUTPUT "${terminal_module}"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:nexus_terminal_vterm>" "${terminal_module}"
    DEPENDS nexus_terminal_vterm
    COMMENT "Staging the terminals' emulator for the application module"
    VERBATIM)
set_source_files_properties(embedded_module.cpp PROPERTIES OBJECT_DEPENDS "${terminal_module}")
add_library(nexus_app_terminal_screens STATIC vterm_module.h embedded_module.cpp "${terminal_module}")
target_include_directories(nexus_app_terminal_screens PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(nexus_app_terminal_screens PRIVATE nexus_app_private_module)
target_compile_options(nexus_app_terminal_screens PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_compile_definitions(nexus_app_terminal_screens PRIVATE
    NEXUS_TERMINAL_MODULE_PATH="${terminal_module}")

if(NEXUS_APP_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # A headless server has none of the window's libraries: the module asks for no more than the application module may.
    add_test(NAME app_terminals_module_loads_no_window_library
        COMMAND ${CMAKE_COMMAND} -DCHECK_FILES= -DPLATFORM=linux -DFORMAT=${app_inputs_format}
                -DTOOL=${app_inputs_tool} -DBINARY=$<TARGET_FILE:nexus_terminal_vterm> -DSANITIZED=OFF
                -P ${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/app_inputs_check.cmake)
    set_tests_properties(app_terminals_module_loads_no_window_library PROPERTIES LABELS "unit;check" TIMEOUT 30)
endif()
