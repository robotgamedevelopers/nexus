# build_unit_core_inputs: core links only its allowed inputs (docs/design/nexus-2.md, "Core dependencies"): the OS
# and its system libraries, and the C and C++ standard libraries. Two checks, and anything else fails the build:
#   at configure, every library a core target names (target_link_libraries) is on this platform's list;
#   at build, every library the probe (a program that calls all of core) loads is on this platform's list, read from
#   the built program itself (otool -L, readelf -d, dumpbin /dependents or llvm-readobj --coff-imports) by
#   cmake/core_inputs_check.cmake.
# Prax is refused first, by name. A layer that needs a new input adds it here, with the reason, in the commit that
# needs it.

if(WIN32)
    set(core_platform windows)
    # advapi32: the owner-only security descriptor of the local endpoints (named pipes).
    # ws2_32: non-blocking UDP sockets for SSP.
    # user32, gdi32, dxgi, dcomp: OS window, GDI DIB fallback, DXGI & DirectComposition presenter.
    set(core_allowed_link_libraries advapi32 ws2_32 user32 gdi32 dxgi dcomp)
elseif(ANDROID)
    set(core_platform android)
    set(core_allowed_link_libraries)
elseif(APPLE)
    set(core_platform apple)
    # System Apple frameworks for window core. Carbon registers the macOS overlay hotkey and holds
    # secure keyboard entry; IOKit says whether the Mac runs on its battery (transcript_style.battery_animation_idle_seconds).
    set(core_allowed_link_libraries
        "-framework appkit" "-framework uikit" "-framework quartzcore"
        "-framework iosurface" "-framework coregraphics" "-framework foundation" "-framework carbon"
        "-framework iokit")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(core_platform linux)
    set(core_allowed_link_libraries)
elseif(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    set(core_platform freebsd)
    set(core_allowed_link_libraries)
else()
    message(FATAL_ERROR "build_unit_core_inputs: no list of allowed inputs for ${CMAKE_SYSTEM_NAME}")
endif()

if(NOT WIN32)
    # The POSIX platform uses the OS thread library for its deferred child reaper.
    list(APPEND core_allowed_link_libraries threads::threads)
endif()

function(core_check_link_libraries target)
    foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(libraries ${target} ${property})
        if(NOT libraries)
            continue()
        endif()
        foreach(library IN LISTS libraries)
            string(REGEX REPLACE "^\\$<LINK_ONLY:(.+)>$" "\\1" library "${library}")
            string(TOLOWER "${library}" lower)
            if(lower MATCHES "prax")
                message(FATAL_ERROR "build_unit_core_inputs: ${target} links ${library}: core links no Prax")
            endif()
            if(TARGET ${library} AND library MATCHES "^nexus_core_")
                continue()
            endif()
            list(FIND core_allowed_link_libraries "${lower}" at)
            if(at EQUAL -1)
                message(FATAL_ERROR "build_unit_core_inputs: ${target} links ${library}, which is not on core's list "
                                    "for ${core_platform} (${core_allowed_link_libraries}); cmake/core_inputs.cmake")
            endif()
        endforeach()
    endforeach()
endfunction()

# The tool that lists what a built program loads.
if(core_platform STREQUAL "apple")
    find_program(core_inputs_tool NAMES otool llvm-otool REQUIRED)
    set(core_inputs_format macho)
elseif(core_platform STREQUAL "windows")
    unset(core_inputs_tool CACHE)
    get_filename_component(linker_dir "${CMAKE_LINKER}" DIRECTORY)
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(core_inputs_readobj NAMES llvm-readobj HINTS "${compiler_dir}" NO_DEFAULT_PATH)
    if(core_inputs_readobj)
        set(core_inputs_tool "${core_inputs_readobj}")
        set(core_inputs_format coff-readobj)
    else()
        find_program(core_inputs_dumpbin NAMES dumpbin HINTS "${linker_dir}" "${compiler_dir}")
        set(core_inputs_tool "${core_inputs_dumpbin}")
        set(core_inputs_format coff-dumpbin)
    endif()
    if(NOT core_inputs_tool)
        message(FATAL_ERROR "build_unit_core_inputs: neither llvm-readobj nor dumpbin beside ${CMAKE_CXX_COMPILER} or ${CMAKE_LINKER}")
    endif()
else()
    if(CMAKE_READELF)
        set(core_inputs_tool "${CMAKE_READELF}")
    else()
        find_program(core_inputs_tool NAMES readelf llvm-readelf REQUIRED)
    endif()
    set(core_inputs_format elf)
endif()

function(core_add_inputs_check program)
    set(sanitized OFF)
    string(TOUPPER "${CMAKE_BUILD_TYPE}" build_type_upper)
    set(flag_vars
        "${CMAKE_CXX_FLAGS}"
        "${CMAKE_CXX_FLAGS_${build_type_upper}}"
        "${CMAKE_EXE_LINKER_FLAGS}"
        "${CMAKE_EXE_LINKER_FLAGS_${build_type_upper}}"
        "$ENV{CXXFLAGS}"
        "$ENV{LDFLAGS}"
    )
    get_target_property(target_compile_opts ${program} COMPILE_OPTIONS)
    if(target_compile_opts)
        list(APPEND flag_vars "${target_compile_opts}")
    endif()
    get_target_property(target_link_opts ${program} LINK_OPTIONS)
    if(target_link_opts)
        list(APPEND flag_vars "${target_link_opts}")
    endif()
    foreach(v IN LISTS flag_vars)
        if(v MATCHES "(-|/)fsanitize=")
            set(sanitized ON)
        endif()
    endforeach()
    if(NOT TARGET build_unit_core_inputs)
        add_custom_target(build_unit_core_inputs ALL)
    endif()
    add_custom_target(build_unit_core_inputs_${program} ALL
        COMMAND ${CMAKE_COMMAND} -DPLATFORM=${core_platform} -DFORMAT=${core_inputs_format} -DTOOL=${core_inputs_tool}
                -DBINARY=$<TARGET_FILE:${program}> -DSANITIZED=${sanitized} -P ${PROJECT_SOURCE_DIR}/cmake/core_inputs_check.cmake
        DEPENDS ${program}
        COMMENT "build_unit_core_inputs: what $<TARGET_FILE_NAME:${program}> loads, against core's list for ${core_platform}"
        VERBATIM)
    add_dependencies(build_unit_core_inputs build_unit_core_inputs_${program})
endfunction()
