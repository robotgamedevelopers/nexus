# Prax, fetched at one of two pins, each a commit of the fork robotgamedevelopers/prax by its archive and the archive's
# SHA-256. Prax is never patched here: a pin is a commit, and a fix is a commit of the fork.
#
# NEXUS_PRAX_PIN picks the pin:
#   fork      the default, and the build every required CI job makes: the fork's nexus-android (fd5c91c6).
#   main      the fork's main (cc3f70a3): upstream pdoane/prax main (f302e457, #170) with the fork's branches merged.
set(NEXUS_PRAX_PIN fork CACHE STRING "The Prax pin: fork (the default, fd5c91c6) or main (the fork's main)")
set_property(CACHE NEXUS_PRAX_PIN PROPERTY STRINGS fork main)

set(nexus_prax_url_fork https://codeload.github.com/robotgamedevelopers/prax/tar.gz/fd5c91c6d677d03f9888ea942d96af699e067f9e)
set(nexus_prax_sha256_fork 01d14feacb2b18127b1347c86bd0f8e40783071fdf0ce8a92e29d5914133647f)
# The main pin: a commit of the fork's main, cc3f70a3. Each Prax change the port needs is merged into the fork's main
# (FORK.md) and bumped here, as a pull request of its own, to that newer commit.
set(nexus_prax_url_main https://codeload.github.com/robotgamedevelopers/prax/tar.gz/da2c9c6d9657f318bb518b155cf22482a90382c7)
set(nexus_prax_sha256_main 923b93955fd90d16ed3bfd6979b92487d8fd6af0b3f0964212f7f99afb451a4f)

if(NOT NEXUS_PRAX_PIN MATCHES "^(fork|main)$")
    message(FATAL_ERROR "NEXUS_PRAX_PIN is '${NEXUS_PRAX_PIN}', not fork or main")
endif()

if(NEXUS_PRAX_PIN STREQUAL "fork")
    # The sprint tab's page runs its scripts in QuickJS (PR_JS) at the fork pin; PR_JS no longer exists upstream.
    set(PR_JS ON CACHE BOOL "" FORCE)
endif()

if(NEXUS_PRAX_PIN STREQUAL "main")
    find_package(Python3 COMPONENTS Interpreter)
    if(NOT Python3_Interpreter_FOUND)
        message(FATAL_ERROR "NEXUS_PRAX_PIN=main: Prax's configure at this pin needs Python 3, which was not found")
    endif()
endif()

FetchContent_Declare(prax
    URL ${nexus_prax_url_${NEXUS_PRAX_PIN}}
    URL_HASH SHA256=${nexus_prax_sha256_${NEXUS_PRAX_PIN}}
    SYSTEM
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(prax)

if(NEXUS_PRAX_PIN STREQUAL "main")
    set(nexus_prax_probe "${prax_SOURCE_DIR}/third_party/.nexus-writable")
    file(WRITE "${nexus_prax_probe}" "")
    if(NOT EXISTS "${nexus_prax_probe}")
        message(FATAL_ERROR "NEXUS_PRAX_PIN=main: Prax's fetched tree ${prax_SOURCE_DIR} is not writable")
    endif()
    file(REMOVE "${nexus_prax_probe}")

    add_compile_definitions(NEXUS_PRAX_UPSTREAM=1)

    # Combined N1b + N2 + N5 moved-library mappings on the main pin:
    #   studio_kit      -> components_kit (links icons publicly)
    #   studio_terminal -> terminal + text_select
    #   html_quickjs    -> html_js (binds SVG & URL itself)
    #   studio_app      -> task_select + text_select (for src/studio_host/studio_host.cpp)
    foreach(moved "studio_kit:components_kit" "studio_terminal:terminal,text_select" "html_quickjs:html_js" "studio_app:task_select,text_select")
        string(REPLACE ":" ";" moved "${moved}")
        list(GET moved 0 old_name)
        list(GET moved 1 new_names)
        string(REPLACE "," ";" new_names "${new_names}")
        list(TRANSFORM new_names PREPEND "prax::")
        if(NOT TARGET prax::${old_name})
            add_library(nexus_prax_moved_${old_name} INTERFACE)
            target_link_libraries(nexus_prax_moved_${old_name} INTERFACE ${new_names})
            add_library(prax::${old_name} ALIAS nexus_prax_moved_${old_name})
        endif()
    endforeach()

    foreach(gone svg_quickjs url_quickjs)
        if(NOT TARGET prax::${gone})
            add_library(nexus_prax_gone_${gone} INTERFACE)
            add_library(prax::${gone} ALIAS nexus_prax_gone_${gone})
        endif()
    endforeach()
else()
    # Upstream moved each module's default constructor into prax::<m>_select (lib/<m>/select, the plan's N4).
    # At the fork pin those constructors live in prax::<m>, so each selector name stands for its module here and
    # targets link prax::<m>_select once for both pins. The flip (the plan's N8) deletes these.
    foreach(sel font text task net http tls fetch process audio)
        if(NOT TARGET prax::${sel}_select)
            add_library(nexus_prax_select_${sel} INTERFACE)
            if(TARGET prax::${sel})
                target_link_libraries(nexus_prax_select_${sel} INTERFACE prax::${sel})
            endif()
            add_library(prax::${sel}_select ALIAS nexus_prax_select_${sel})
        endif()
    endforeach()
endif()
