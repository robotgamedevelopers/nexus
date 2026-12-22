# build_unit_app_inputs: enforces docs/design/nexus-2.md ("Application dependencies" and "No Node, TypeScript or Python")
# and docs/design/nexus-2-layers.md (A1): no .js/.ts/.py files, no node/python invocations, and no Prax or disallowed
# runtime libraries in A1.

if(WIN32)
    set(app_platform windows)
    set(app_allowed_link_libraries advapi32)
elseif(ANDROID)
    set(app_platform android)
    set(app_allowed_link_libraries dl)
elseif(APPLE)
    set(app_platform apple)
    set(app_allowed_link_libraries)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(app_platform linux)
    set(app_allowed_link_libraries dl ${CMAKE_DL_LIBS})
elseif(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    set(app_platform freebsd)
    set(app_allowed_link_libraries)
else()
    message(FATAL_ERROR "build_unit_app_inputs: no list of allowed inputs for ${CMAKE_SYSTEM_NAME}")
endif()

function(app_check_link_libraries target)
    foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(libraries ${target} ${property})
        if(NOT libraries)
            continue()
        endif()
        foreach(library IN LISTS libraries)
            if(library STREQUAL "")
                continue()
            endif()
            string(TOLOWER "${library}" lower)
            if(lower MATCHES "prax")
                message(FATAL_ERROR "build_unit_app_inputs: ${target} links ${library}: app runtime A1 links no Prax")
            endif()
            if(TARGET ${library} AND library MATCHES "^nexus_(core|app)_")
                continue()
            endif()
            list(FIND app_allowed_link_libraries "${lower}" at)
            if(at EQUAL -1)
                message(FATAL_ERROR "build_unit_app_inputs: ${target} links ${library}, not on app A1 list for ${app_platform}")
            endif()
        endforeach()
    endforeach()
endfunction()

# Prax reaches `target` only through `via` (empty: not at all), however deep (roadmap row 4.3): the window child's
# application module links the Prax window layer, and nothing else of the app does. Walks the targets `target` links,
# through LINK_LIBRARIES and INTERFACE_LINK_LIBRARIES, skipping `via`.
function(app_check_prax_only_through target via)
    set(pending ${target})
    set(seen)
    while(pending)
        list(POP_FRONT pending current)
        if(current IN_LIST seen)
            continue()
        endif()
        list(APPEND seen ${current})
        foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(libraries ${current} ${property})
            if(NOT libraries)
                continue()
            endif()
            foreach(library IN LISTS libraries)
                string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" library "${library}")
                if(library STREQUAL "" OR library STREQUAL via)
                    continue()
                endif()
                string(TOLOWER "${library}" lower)
                if(lower MATCHES "prax")
                    message(FATAL_ERROR "build_unit_app_inputs: ${target} reaches ${library} through ${current}: "
                        "Prax is the window's, linked only through ${via}")
                endif()
                if(TARGET ${library})
                    list(APPEND pending ${library})
                endif()
            endforeach()
        endforeach()
    endwhile()
endfunction()

if(app_platform STREQUAL "apple")
    find_program(app_inputs_tool NAMES otool llvm-otool REQUIRED)
    set(app_inputs_format macho)
elseif(app_platform STREQUAL "windows")
    get_filename_component(linker_dir "${CMAKE_LINKER}" DIRECTORY)
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(app_inputs_tool NAMES llvm-readobj HINTS "${compiler_dir}" NO_DEFAULT_PATH)
    set(app_inputs_format coff-readobj)
    if(NOT app_inputs_tool)
        find_program(app_inputs_tool NAMES dumpbin HINTS "${linker_dir}" "${compiler_dir}")
        set(app_inputs_format coff-dumpbin)
    endif()
    # A reconfigure (a kept build directory) finds app_inputs_tool cached and skips the search above: the
    # format follows the tool found, or dumpbin is run with llvm-readobj's flags and reports nothing.
    if(app_inputs_tool MATCHES "dumpbin(\\.exe)?$")
        set(app_inputs_format coff-dumpbin)
    endif()
    if(NOT app_inputs_tool)
        message(FATAL_ERROR "build_unit_app_inputs: neither llvm-readobj nor dumpbin found")
    endif()
else()
    if(CMAKE_READELF)
        set(app_inputs_tool "${CMAKE_READELF}")
    else()
        find_program(app_inputs_tool NAMES readelf llvm-readelf REQUIRED)
    endif()
    set(app_inputs_format elf)
endif()

function(app_add_inputs_check source_root)
    set(binary_targets ${ARGN})
    string(TOUPPER "${CMAKE_BUILD_TYPE}" build_type_upper)
    set(base_flag_vars
        "${CMAKE_CXX_FLAGS}"
        "${CMAKE_CXX_FLAGS_${build_type_upper}}"
        "${CMAKE_C_FLAGS}"
        "${CMAKE_C_FLAGS_${build_type_upper}}"
        "${CMAKE_EXE_LINKER_FLAGS}"
        "${CMAKE_EXE_LINKER_FLAGS_${build_type_upper}}"
        "${CMAKE_SHARED_LINKER_FLAGS}"
        "${CMAKE_SHARED_LINKER_FLAGS_${build_type_upper}}"
        "$ENV{CXXFLAGS}"
        "$ENV{CFLAGS}"
        "$ENV{LDFLAGS}"
    )
    set(commands)
    foreach(binary_target IN LISTS binary_targets)
        set(sanitized OFF)
        set(flag_vars ${base_flag_vars})
        get_target_property(target_compile_opts ${binary_target} COMPILE_OPTIONS)
        if(target_compile_opts)
            list(APPEND flag_vars "${target_compile_opts}")
        endif()
        get_target_property(target_link_opts ${binary_target} LINK_OPTIONS)
        if(target_link_opts)
            list(APPEND flag_vars "${target_link_opts}")
        endif()
        foreach(v IN LISTS flag_vars)
            if(v MATCHES "(-|/)fsanitize=")
                set(sanitized ON)
            endif()
        endforeach()
        list(APPEND commands
            COMMAND ${CMAKE_COMMAND} -DSOURCE_ROOT=${source_root} -DPLATFORM=${app_platform}
                    -DFORMAT=${app_inputs_format} -DTOOL=${app_inputs_tool}
                    -DBINARY=$<TARGET_FILE:${binary_target}> -DSANITIZED=${sanitized}
                    -P ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/app_inputs_check.cmake)
    endforeach()
    add_custom_target(build_unit_app_inputs ALL
        ${commands}
        DEPENDS ${binary_targets}
        COMMENT "build_unit_app_inputs: runtime hygiene (.js/.ts/.py/node/python ban) and binary closure"
        VERBATIM)
endfunction()
