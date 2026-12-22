# Writes vendor/crates/crates.tar and vendor/crates/MANIFEST.tsv from the Cargo.lock files cmake/cargo_vendor.cmake
# lists: `cargo fetch` of all of them (every platform's crates) into a scratch cargo home, then the .crate files exactly
# as crates.io served them, each checked against its Cargo.lock checksum, packed in name order with one fixed time.
# Run it after changing any Cargo.lock, on a machine that can reach crates.io; it is the only step that needs to:
#
#   cmake -P cmake/cargo_vendor_pack.cmake [-DCARGO=/path/to/cargo] [-DSCRATCH_PARENT=/a/directory]
#
# Then commit both files (the archive goes to Git LFS by .gitattributes). It refuses a crate whose licence does not
# pass the list in cmake/cargo_vendor.cmake, and a lock file under app/, core/ or scripts/ that the list leaves out.

include("${CMAKE_CURRENT_LIST_DIR}/cargo_vendor.cmake")
set(root "${NEXUS_CARGO_VENDOR_REPO_ROOT}")

if(NOT DEFINED CARGO OR CARGO STREQUAL "")
    find_program(CARGO NAMES cargo
        HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin"
              "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin")
endif()
if(NOT CARGO)
    message(FATAL_ERROR "cargo_vendor_pack: cargo not found; pass -DCARGO=<cargo>")
endif()
if(NOT DEFINED SCRATCH_PARENT OR SCRATCH_PARENT STREQUAL "")
    if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
        set(SCRATCH_PARENT "$ENV{TMPDIR}")
    else()
        set(SCRATCH_PARENT "/tmp")
    endif()
endif()
nexus_cargo_vendor_make_scratch("${SCRATCH_PARENT}" nexus-cargo-vendor-pack SCRATCH)

nexus_cargo_vendor_unlisted_locks("${root}" unlisted)
if(NOT unlisted STREQUAL "")
    message(FATAL_ERROR "cargo_vendor_pack: these lock files are not in NEXUS_CARGO_VENDOR_LOCKS "
        "(cmake/cargo_vendor.cmake):\n${unlisted}")
endif()

set(locks)
foreach(lock IN LISTS NEXUS_CARGO_VENDOR_LOCKS)
    list(APPEND locks "${root}/${lock}")
endforeach()
nexus_cargo_lock_crates(want lock_errors ${locks})
if(NOT lock_errors STREQUAL "")
    message(FATAL_ERROR "cargo_vendor_pack:\n${lock_errors}")
endif()

# A cargo home of its own, so the .crate files are the ones crates.io serves now, and run from the scratch directory,
# so no .cargo/config.toml of the repository or a build directory applies. No --target: every platform's crates.
set(home "${SCRATCH}/cargo-home")
file(MAKE_DIRECTORY "${home}")
foreach(lock IN LISTS NEXUS_CARGO_VENDOR_LOCKS)
    get_filename_component(dir "${root}/${lock}" DIRECTORY)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=CARGO_NET_OFFLINE "CARGO_HOME=${home}"
            "${CARGO}" fetch --locked --manifest-path "${dir}/Cargo.toml"
        WORKING_DIRECTORY "${SCRATCH}"
        RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        file(REMOVE_RECURSE "${SCRATCH}")
        message(FATAL_ERROR "cargo_vendor_pack: cargo fetch --locked for ${lock} failed (exit ${rc})")
    endif()
endforeach()

# Every crate the locks name, and nothing else: its .crate checked against Cargo.lock, its licence read from the
# Cargo.toml inside it.
file(MAKE_DIRECTORY "${SCRATCH}/crates" "${SCRATCH}/licence")
set(rows)
set(problems)
set(files)
foreach(crate IN LISTS want)
    string(REPLACE "\t" ";" parts "${crate}")
    list(GET parts 0 name)
    list(GET parts 1 version)
    list(GET parts 2 checksum)
    file(GLOB fetched "${home}/registry/cache/*/${name}-${version}.crate")
    list(LENGTH fetched fetched_count)
    if(NOT fetched_count EQUAL 1)
        list(APPEND problems "${name} ${version}: cargo fetch left ${fetched_count} .crate files for it")
        continue()
    endif()
    file(SHA256 "${fetched}" got)
    if(NOT got STREQUAL checksum)
        list(APPEND problems "${name} ${version}: the fetched .crate has SHA-256 ${got}; Cargo.lock locks ${checksum}")
        continue()
    endif()
    file(COPY_FILE "${fetched}" "${SCRATCH}/crates/${name}-${version}.crate")
    list(APPEND files "crates/${name}-${version}.crate")
    file(ARCHIVE_EXTRACT INPUT "${fetched}" DESTINATION "${SCRATCH}/licence" PATTERNS "${name}-${version}/Cargo.toml")
    set(license "")
    if(EXISTS "${SCRATCH}/licence/${name}-${version}/Cargo.toml")
        file(STRINGS "${SCRATCH}/licence/${name}-${version}/Cargo.toml" license_lines REGEX "^license = ")
        foreach(line IN LISTS license_lines)
            if(line MATCHES "^license = \"([^\"]+)\"$")
                set(license "${CMAKE_MATCH_1}")
            endif()
        endforeach()
    endif()
    if(license STREQUAL "")
        list(APPEND problems "${name} ${version}: no SPDX licence in its Cargo.toml (read its licence file and decide)")
        continue()
    endif()
    nexus_cargo_vendor_license_error("${license}" bad)
    if(NOT bad STREQUAL "")
        list(APPEND problems "${name} ${version}: licence \"${license}\" does not pass: ${bad}")
    endif()
    list(APPEND rows "crate\t${name}\t${version}\t${checksum}\t${license}")
endforeach()
if(problems)
    file(REMOVE_RECURSE "${SCRATCH}")
    string(REPLACE ";" "\n" problems "${problems}")
    message(FATAL_ERROR "cargo_vendor_pack:\n${problems}")
endif()

# The .crate files in name order with one fixed time.
list(SORT files)
string(REPLACE ";" "\n" file_list "${files}")
file(WRITE "${SCRATCH}/files.txt" "${file_list}\n")
set(archive "${root}/${NEXUS_CARGO_VENDOR_ARCHIVE_REL}")
file(MAKE_DIRECTORY "${root}/${NEXUS_CARGO_VENDOR_REL}")
file(REMOVE "${archive}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${archive}" --format=gnutar "--mtime=01 Jan 1980 00:00:00 GMT"
        --files-from=files.txt
    WORKING_DIRECTORY "${SCRATCH}"
    RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    file(REMOVE_RECURSE "${SCRATCH}")
    message(FATAL_ERROR "cargo_vendor_pack: packing ${archive} failed (exit ${rc})")
endif()
file(SHA256 "${archive}" sha)
file(SIZE "${archive}" size)

set(manifest "${root}/${NEXUS_CARGO_VENDOR_REL}/MANIFEST.tsv")
string(REPLACE ";" "\n" rows "${rows}")
string(REPLACE ";" "\n#  " lock_names "${NEXUS_CARGO_VENDOR_LOCKS}")
file(WRITE "${manifest}"
    "# The crates in vendor/crates/crates.tar (Git LFS): the .crate file, as crates.io serves it, of every registry crate\n"
    "# these lock files name, for every platform:\n#  ${lock_names}\n"
    "# Written by cmake -P cmake/cargo_vendor_pack.cmake; never edited by hand. cargo_vendor_manifest_test checks it\n"
    "# against the lock files; configure checks the archive against its SHA-256 and each .crate against Cargo.lock\n"
    "# (cmake/cargo_vendor.cmake).\n"
    "# archive <SHA-256> <bytes>, then crate <name> <version> <Cargo.lock checksum> <licence, from its Cargo.toml>.\n"
    "archive\t${sha}\t${size}\n"
    "${rows}\n")
file(REMOVE_RECURSE "${SCRATCH}")
list(LENGTH want want_count)
message(STATUS "cargo_vendor_pack: ${want_count} crates, ${size} bytes, SHA-256 ${sha}")
