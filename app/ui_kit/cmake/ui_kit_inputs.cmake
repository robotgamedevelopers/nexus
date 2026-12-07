if(WIN32)
    set(ui_kit_platform windows)
elseif(APPLE)
    set(ui_kit_platform apple)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(ui_kit_platform linux)
elseif(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    set(ui_kit_platform freebsd)
else()
    message(FATAL_ERROR "ui_kit_inputs: unsupported platform ${CMAKE_SYSTEM_NAME}")
endif()

if(ui_kit_platform STREQUAL "apple")
    find_program(ui_kit_inputs_tool NAMES otool llvm-otool REQUIRED)
    set(ui_kit_inputs_format macho)
elseif(ui_kit_platform STREQUAL "windows")
    get_filename_component(linker_dir "${CMAKE_LINKER}" DIRECTORY)
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(ui_kit_llvm_readobj NAMES llvm-readobj HINTS "${compiler_dir}" NO_DEFAULT_PATH)
    if(ui_kit_llvm_readobj)
        set(ui_kit_inputs_tool "${ui_kit_llvm_readobj}")
        set(ui_kit_inputs_format coff-readobj)
    else()
        find_program(ui_kit_dumpbin NAMES dumpbin HINTS "${linker_dir}" "${compiler_dir}")
        if(NOT ui_kit_dumpbin)
            message(FATAL_ERROR "ui_kit_inputs: neither llvm-readobj nor dumpbin found")
        endif()
        set(ui_kit_inputs_tool "${ui_kit_dumpbin}")
        set(ui_kit_inputs_format coff-dumpbin)
    endif()
else()
    if(CMAKE_READELF)
        set(ui_kit_inputs_tool "${CMAKE_READELF}")
    else()
        find_program(ui_kit_inputs_tool NAMES readelf llvm-readelf REQUIRED)
    endif()
    set(ui_kit_inputs_format elf)
endif()

function(ui_kit_add_inputs_check program)
    set(is_sanitized OFF)
    if(APP_UI_KIT_SANITIZED OR "${CMAKE_CXX_FLAGS}" MATCHES "-fsanitize=")
        set(is_sanitized ON)
    endif()
    add_custom_target(nexus_ui_kit_inputs ALL
        COMMAND ${CMAKE_COMMAND}
            -DPLATFORM=${ui_kit_platform}
            -DFORMAT=${ui_kit_inputs_format}
            -DTOOL=${ui_kit_inputs_tool}
            -DBINARY=$<TARGET_FILE:${program}>
            -DSANITIZED=${is_sanitized}
            -P "${CMAKE_CURRENT_LIST_DIR}/cmake/ui_kit_inputs_check.cmake"
        DEPENDS ${program}
        COMMENT "ui_kit_inputs: checking $<TARGET_FILE_NAME:${program}> has zero Prax/GPU/Window dependencies"
        VERBATIM)
endfunction()
