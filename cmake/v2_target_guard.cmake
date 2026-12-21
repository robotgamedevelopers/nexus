# Top-level Nexus v2 target guard (build-ci-provenance.md H7):
# - Never silently fall back to legacy v1 when NEXUS_V1_LEGACY=OFF.
# - Never silently drop app/ and scripts/ on targets where unified v2 is not supported.
include_guard(GLOBAL)

function(nexus_check_v2_top_level_target)
    cmake_parse_arguments(ARG "" "SYSTEM_NAME;CROSSCOMPILING;V1_LEGACY;V2_CORE_ONLY;OUT_MODE;OUT_ERROR" "" ${ARGN})

    if(ARG_V1_LEGACY)
        set(${ARG_OUT_MODE} "V1_LEGACY" PARENT_SCOPE)
        set(${ARG_OUT_ERROR} "" PARENT_SCOPE)
        return()
    endif()

    if(ARG_SYSTEM_NAME STREQUAL "iOS" OR ARG_SYSTEM_NAME STREQUAL "Android" OR ARG_SYSTEM_NAME STREQUAL "watchOS")
        set(${ARG_OUT_MODE} "REFUSE" PARENT_SCOPE)
        set(${ARG_OUT_ERROR}
            "Nexus v2 top-level build (NEXUS_V1_LEGACY=OFF) does not support CMAKE_SYSTEM_NAME='${ARG_SYSTEM_NAME}' and will not silently fall back to v1. Configure core/ directly (cmake -S core ...) for core-only cross-builds, or pass -DNEXUS_V1_LEGACY=ON explicitly for the legacy v1 mobile/watch client."
            PARENT_SCOPE)
        return()
    endif()

    set(_unified_supported FALSE)
    if(NOT ARG_CROSSCOMPILING AND (ARG_SYSTEM_NAME STREQUAL "Darwin" OR ARG_SYSTEM_NAME STREQUAL "Linux"))
        set(_unified_supported TRUE)
    endif()

    if(_unified_supported)
        if(ARG_V2_CORE_ONLY)
            set(${ARG_OUT_MODE} "CORE_ONLY" PARENT_SCOPE)
        else()
            set(${ARG_OUT_MODE} "UNIFIED" PARENT_SCOPE)
        endif()
        set(${ARG_OUT_ERROR} "" PARENT_SCOPE)
        return()
    endif()

    if(ARG_V2_CORE_ONLY)
        set(${ARG_OUT_MODE} "CORE_ONLY" PARENT_SCOPE)
        set(${ARG_OUT_ERROR} "" PARENT_SCOPE)
        return()
    endif()

    set(${ARG_OUT_MODE} "REFUSE" PARENT_SCOPE)
    set(${ARG_OUT_ERROR}
        "Nexus v2 top-level build cannot silently drop app/ and scripts/ on target '${ARG_SYSTEM_NAME}' (crosscompiling=${ARG_CROSSCOMPILING}). Configure a standalone layer (cmake -S core ... or cmake -S app ...), pass -DNEXUS_V2_CORE_ONLY=ON explicitly for core-only, or pass -DNEXUS_V1_LEGACY=ON for legacy v1."
        PARENT_SCOPE)
endfunction()
