# Verifies Engine Layer A8 (app/drivers) contains zero Python/Node/TypeScript runtime files
# and links zero forbidden libraries (zero Prax, Python, Node, libcrypto, OpenSSL, PostgreSQL, Redis).
if(WIN32)
    set(app_drivers_platform windows)
    set(app_drivers_allowed_libs kernel32 advapi32)
elseif(APPLE)
    set(app_drivers_platform apple)
    set(app_drivers_allowed_libs)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(app_drivers_platform linux)
    set(app_drivers_allowed_libs pthread)
elseif(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    set(app_drivers_platform freebsd)
    set(app_drivers_allowed_libs thr)
else()
    message(FATAL_ERROR "build_unit_app_drivers_inputs: unsupported platform ${CMAKE_SYSTEM_NAME}")
endif()

function(app_drivers_check_sources src_dir)
    # Scans strictly inside app/drivers source dir (never parents or system dirs).
    file(GLOB_RECURSE script_files
        "${src_dir}/*.py" "${src_dir}/*.pyc"
        "${src_dir}/*.js" "${src_dir}/*.mjs" "${src_dir}/*.cjs"
        "${src_dir}/*.ts" "${src_dir}/*.mts")
    if(script_files)
        message(FATAL_ERROR "build_unit_app_drivers_inputs: forbidden script runtime files under app/drivers: ${script_files}")
    endif()
endfunction()

function(app_drivers_check_link_libraries target)
    foreach(prop LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(libs ${target} ${prop})
        if(NOT libs)
            continue()
        endif()
        foreach(lib IN LISTS libs)
            string(TOLOWER "${lib}" lower)
            if(lower MATCHES "prax|python|postgres|libpq|hiredis|redis|node|libcrypto|libssl|openssl")
                message(FATAL_ERROR "build_unit_app_drivers_inputs: ${target} links forbidden library ${lib}")
            endif()
            if(TARGET ${lib} AND (lib MATCHES "^nexus_app_drivers" OR lib MATCHES "^nexus_app_store"))
                continue()
            endif()
            list(FIND app_drivers_allowed_libs "${lower}" at)
            if(at EQUAL -1 AND NOT lower MATCHES "threads::threads")
                message(FATAL_ERROR "build_unit_app_drivers_inputs: ${target} links ${lib}, outside allowed list (${app_drivers_allowed_libs})")
            endif()
        endforeach()
    endforeach()
endfunction()

function(app_drivers_add_inputs_check program)
    set(sanitized OFF)
    string(CONCAT san_flags "${CMAKE_CXX_FLAGS}" " " "${CMAKE_EXE_LINKER_FLAGS}")
    if(san_flags MATCHES "(-|/)fsanitize=")
        set(sanitized ON)
    endif()
    if(APPLE)
        find_program(app_drivers_inputs_tool NAMES otool llvm-otool REQUIRED)
        set(fmt macho)
    elseif(WIN32)
        get_filename_component(linker_dir "${CMAKE_LINKER}" DIRECTORY)
        get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        find_program(app_drivers_inputs_tool NAMES llvm-readobj HINTS "${compiler_dir}" NO_DEFAULT_PATH)
        set(fmt coff-readobj)
        if(NOT app_drivers_inputs_tool)
            find_program(app_drivers_inputs_tool NAMES dumpbin HINTS "${linker_dir}" "${compiler_dir}")
            set(fmt coff-dumpbin)
        endif()
        # A reconfigure (a kept build directory) finds app_drivers_inputs_tool cached and skips the search above: the
        # format follows the tool found, or dumpbin is run with llvm-readobj's flags and reports nothing.
        if(app_drivers_inputs_tool MATCHES "dumpbin(\\.exe)?$")
            set(fmt coff-dumpbin)
        endif()
        if(NOT app_drivers_inputs_tool)
            message(FATAL_ERROR "build_unit_app_drivers_inputs: neither llvm-readobj nor dumpbin beside ${CMAKE_CXX_COMPILER} or ${CMAKE_LINKER}")
        endif()
    else()
        find_program(app_drivers_inputs_tool NAMES readelf llvm-readelf REQUIRED)
        set(fmt elf)
    endif()
    add_custom_target(build_unit_app_drivers_inputs ALL
        COMMAND ${CMAKE_COMMAND} -DPLATFORM=${app_drivers_platform} -DFORMAT=${fmt} -DSANITIZED=${sanitized}
                -DTOOL=${app_drivers_inputs_tool} -DBINARY=$<TARGET_FILE:${program}>
                -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/app_drivers_inputs_check.cmake
        DEPENDS ${program}
        COMMENT "build_unit_app_drivers_inputs: verifying $<TARGET_FILE_NAME:${program}> has zero forbidden libs/scripts"
        VERBATIM)
endfunction()
