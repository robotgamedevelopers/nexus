# Fail configure when the locked crates for the one target being built are not in the cargo cache.
# A cache filled by `cargo build` holds only the host. `cargo metadata` with no platform filter also
# resolves every other target (atomic-polyfill, the windows_* crates) and then tries to download them.
# Call this only when the build itself passes --offline.
# When vendor/crates/crates.tar.xz is checked out, the build reads the crates from it instead of the cache, so this
# check passes with no cache and no network (cmake/cargo_vendor.cmake).

include("${CMAKE_CURRENT_LIST_DIR}/cargo_vendor.cmake")

function(nexus_cargo_require_offline_cache)
    cmake_parse_arguments(NCOC "" "CARGO;RUSTC;MANIFEST;TARGET;LABEL" "ENV" ${ARGN})
    if(NCOC_CARGO STREQUAL "" OR NCOC_MANIFEST STREQUAL "" OR NCOC_LABEL STREQUAL "")
        message(FATAL_ERROR "nexus_cargo_require_offline_cache: CARGO, MANIFEST and LABEL are required")
    endif()
    if(NOT IS_ABSOLUTE "${NCOC_MANIFEST}")
        get_filename_component(NCOC_MANIFEST "${NCOC_MANIFEST}" ABSOLUTE)
    endif()
    nexus_cargo_vendor_setup()
    get_property(vendor_state GLOBAL PROPERTY NEXUS_CARGO_VENDOR_STATE)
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
    if(cache_miss AND vendor_state STREQUAL "vendored")
        get_property(vendor_dir GLOBAL PROPERTY NEXUS_CARGO_VENDOR_DIR)
        message(FATAL_ERROR
            "${NCOC_LABEL}: the vendored crates (${NEXUS_CARGO_VENDOR_ARCHIVE_REL}, extracted at ${vendor_dir}) do not "
            "hold the locked crates for ${triple}.\n"
            "cargo metadata --locked --offline --filter-platform ${triple} failed: ${meta_err}\n"
            "Write the archive again (this needs crates.io once): cmake -P ${NEXUS_CARGO_VENDOR_REPO_ROOT}/cmake/cargo_vendor_pack.cmake")
    endif()
    if(cache_miss)
        if(vendor_state STREQUAL "pointer")
            set(vendor_said "${NEXUS_CARGO_VENDOR_ARCHIVE_REL} is checked out as a Git LFS pointer, not the archive")
        elseif(vendor_state STREQUAL "off")
            set(vendor_said "the vendored crates are off (-DNEXUS_CARGO_VENDOR=OFF)")
        else()
            set(vendor_said "${NEXUS_CARGO_VENDOR_ARCHIVE_REL} is not in this checkout")
        endif()
        message(FATAL_ERROR
            "${NCOC_LABEL}: the locked crates for ${triple} are not in this cargo cache, so the offline build cannot see them, "
            "and ${vendor_said}.\n"
            "cargo metadata --locked --offline --filter-platform ${triple} failed: ${meta_err}\n"
            "Get the vendored crates once from this clone's own remote (no crates.io; every platform; then the build needs no network):\n"
            "  git lfs pull --include=${NEXUS_CARGO_VENDOR_ARCHIVE_REL}\n"
            "Or fetch them into the cargo cache once, then configure again:\n"
            "  cargo fetch --locked --target ${triple} --manifest-path ${NCOC_MANIFEST}")
    endif()
    message(FATAL_ERROR
        "${NCOC_LABEL}: cargo metadata --locked --offline --filter-platform ${triple} failed: ${meta_err}")
endfunction()
