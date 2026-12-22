# Fail configure when the locked crates for the one target being built are not in the cargo cache.
# A cache filled by `cargo build` holds only the host. `cargo metadata` with no platform filter also
# resolves every other target (atomic-polyfill, the windows_* crates) and then tries to download them.
# Call this only when the build itself passes --offline.

function(nexus_cargo_require_offline_cache)
    cmake_parse_arguments(NCOC "" "CARGO;RUSTC;MANIFEST;TARGET;LABEL" "ENV" ${ARGN})
    if(NCOC_CARGO STREQUAL "" OR NCOC_MANIFEST STREQUAL "" OR NCOC_LABEL STREQUAL "")
        message(FATAL_ERROR "nexus_cargo_require_offline_cache: CARGO, MANIFEST and LABEL are required")
    endif()
    if(NOT IS_ABSOLUTE "${NCOC_MANIFEST}")
        get_filename_component(NCOC_MANIFEST "${NCOC_MANIFEST}" ABSOLUTE)
    endif()
    set(triple "${NCOC_TARGET}")
    if(triple STREQUAL "")
        set(rustc "${NCOC_RUSTC}")
        if(rustc STREQUAL "")
            cmake_path(GET NCOC_CARGO PARENT_PATH ncoc_bin)
            if(EXISTS "${ncoc_bin}/rustc")
                set(rustc "${ncoc_bin}/rustc")
            elseif(EXISTS "${ncoc_bin}/rustc.exe")
                set(rustc "${ncoc_bin}/rustc.exe")
            else()
                message(FATAL_ERROR "${NCOC_LABEL}: rustc not found beside ${NCOC_CARGO}")
            endif()
        endif()
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env ${NCOC_ENV} "${rustc}" -vV
            RESULT_VARIABLE rustc_rc
            OUTPUT_VARIABLE rustc_out
            ERROR_VARIABLE rustc_err
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_STRIP_TRAILING_WHITESPACE)
        if(NOT rustc_rc EQUAL 0)
            message(FATAL_ERROR "${NCOC_LABEL}: rustc -vV failed: ${rustc_err}")
        endif()
        if(NOT rustc_out MATCHES "host: ([^ \t\r\n]+)")
            message(FATAL_ERROR "${NCOC_LABEL}: rustc -vV did not name a host")
        endif()
        set(triple "${CMAKE_MATCH_1}")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env ${NCOC_ENV} "CARGO_NET_OFFLINE=true"
                "${NCOC_CARGO}" metadata --locked --offline --format-version 1
                --filter-platform "${triple}"
                --manifest-path "${NCOC_MANIFEST}"
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        RESULT_VARIABLE meta_rc
        OUTPUT_VARIABLE meta_out
        ERROR_VARIABLE meta_err
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE)
    if(meta_rc EQUAL 0)
        return()
    endif()
    if(meta_err STREQUAL "" AND NOT meta_out STREQUAL "")
        set(meta_err "${meta_out}")
    endif()
    string(TOLOWER "${meta_err}" meta_low)
    set(cache_miss FALSE)
    # Cargo's own words only. A bare "offline" also matches a stale lock
    # ("use --offline instead") and a checkout path that contains the word.
    if(meta_low MATCHES "you're using offline mode" OR meta_low MATCHES "--offline was specified"
       OR meta_low MATCHES "failed to download" OR meta_low MATCHES "no matching package named")
        set(cache_miss TRUE)
    endif()
    if(cache_miss)
        message(FATAL_ERROR
            "${NCOC_LABEL}: the locked crates for ${triple} are not in this cargo cache, so the offline build cannot see them.\n"
            "cargo metadata --locked --offline --filter-platform ${triple} failed: ${meta_err}\n"
            "Fetch them once, then configure again:\n"
            "  cargo fetch --locked --target ${triple} --manifest-path ${NCOC_MANIFEST}")
    endif()
    message(FATAL_ERROR
        "${NCOC_LABEL}: cargo metadata --locked --offline --filter-platform ${triple} failed: ${meta_err}")
endfunction()
