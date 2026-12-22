# A signed bundle's files go in before its signature, in its link step (Nexus.app, cmake/package_client_module.cmake;
# the iOS app, cmake/ios.cmake).
#
# nexus_bundle_resources(<target> <location> <file>...) copies the files into the bundle's content directory
# (<bundle>/Contents/<location> on macOS, <bundle>/<location> on iOS; an empty location is the directory itself) as a
# PRE_LINK step of <target>, and names them in its LINK_DEPENDS: the copy is part of the link rule, so the signing after
# the link (POST_BUILD) always seals the final files, and a changed file relinks the program and signs it again.
#
# A file listed as a MACOSX_PACKAGE_LOCATION source instead is copied by a step of its own that Unix Makefiles (CMake's
# default on macOS, and the build docs/README.md gives) runs beside the link: under a parallel make the signing hashed
# a file still being copied, and codesign --verify said "a sealed resource is missing or invalid".
# nexus_check_signed_bundle(<target>) refuses such a source on a signed bundle at configure time, once the whole tree
# is read, so a source added later is checked as well.
function(nexus_bundle_resources target location)
    set(files "")
    foreach(file IN LISTS ARGN)
        get_filename_component(file "${file}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        list(APPEND files "${file}")
    endforeach()
    if(files STREQUAL "")
        return()
    endif()
    if(location STREQUAL "")
        set(dest "$<TARGET_BUNDLE_CONTENT_DIR:${target}>")
    else()
        set(dest "$<TARGET_BUNDLE_CONTENT_DIR:${target}>/${location}")
    endif()
    add_custom_command(TARGET ${target} PRE_LINK
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dest}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${files} "${dest}"
        VERBATIM)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${files})
endfunction()

function(_nexus_refuse_packaged_sources target)
    get_target_property(sources ${target} SOURCES)
    get_target_property(source_dir ${target} SOURCE_DIR)
    foreach(source IN LISTS sources)
        if(source MATCHES "\\$<")
            continue()
        endif()
        if(NOT IS_ABSOLUTE "${source}")
            set(source "${source_dir}/${source}")
        endif()
        get_source_file_property(location "${source}" TARGET_DIRECTORY ${target} MACOSX_PACKAGE_LOCATION)
        if(NOT location STREQUAL "NOTFOUND")
            message(FATAL_ERROR "nexus: ${source} is a MACOSX_PACKAGE_LOCATION source of the signed bundle "
                "${target}: a parallel build copies it beside the link and its signing. Copy it with "
                "nexus_bundle_resources(${target} <location> <file>) (cmake/bundle_resources.cmake).")
        endif()
    endforeach()
endfunction()

# nexus_check_signed_bundle(<target> [NOW]): NOW checks at once, for a target made in a call already deferred to the
# end of the tree (cmake/ios.cmake). A deferred call's arguments are read when it runs, where ${target} is gone: EVAL
# writes the name in now.
function(nexus_check_signed_bundle target)
    if("NOW" IN_LIST ARGN)
        _nexus_refuse_packaged_sources(${target})
        return()
    endif()
    cmake_language(EVAL CODE
        "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL _nexus_refuse_packaged_sources [[${target}]])")
endfunction()
