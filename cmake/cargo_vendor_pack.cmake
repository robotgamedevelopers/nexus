# Writes vendor/crates/crates.tar.xz and vendor/crates/MANIFEST.tsv from the Cargo.lock files cmake/cargo_vendor.cmake
# lists: `cargo vendor` of all of them at once (every platform's crates), packed in file-name order with fixed times.
# Run it after changing any Cargo.lock, on a machine that can reach crates.io; it is the only step that needs to:
#
#   cmake -P cmake/cargo_vendor_pack.cmake [-DCARGO=/path/to/cargo] [-DSCRATCH=/a/scratch/directory]
#
# Then commit both files (the archive goes to Git LFS by .gitattributes). It refuses a crate whose licence is not on
# the list in cmake/cargo_vendor.cmake, and a lock file under app/, core/ or scripts/ that the list leaves out.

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
if(NOT DEFINED SCRATCH OR SCRATCH STREQUAL "")
    if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
        set(SCRATCH "$ENV{TMPDIR}/nexus-cargo-vendor-pack")
    else()
        set(SCRATCH "/tmp/nexus-cargo-vendor-pack")
    endif()
endif()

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

file(REMOVE_RECURSE "${SCRATCH}")
file(MAKE_DIRECTORY "${SCRATCH}")
set(args vendor --locked --versioned-dirs)
set(first TRUE)
foreach(lock IN LISTS NEXUS_CARGO_VENDOR_LOCKS)
    get_filename_component(dir "${root}/${lock}" DIRECTORY)
    if(first)
        list(APPEND args --manifest-path "${dir}/Cargo.toml")
        set(first FALSE)
    else()
        list(APPEND args --sync "${dir}/Cargo.toml")
    endif()
endforeach()
list(APPEND args "${SCRATCH}/crates")
# From the scratch directory, so no .cargo/config.toml of the repository or a build directory applies.
execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=CARGO_NET_OFFLINE "${CARGO}" ${args}
    WORKING_DIRECTORY "${SCRATCH}"
    RESULT_VARIABLE rc
    OUTPUT_QUIET)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "cargo_vendor_pack: cargo ${args} failed (exit ${rc})")
endif()

# Every crate the locks name, and nothing else, with the licence its own Cargo.toml declares.
set(rows)
set(problems)
foreach(crate IN LISTS want)
    string(REPLACE "\t" ";" parts "${crate}")
    list(GET parts 0 name)
    list(GET parts 1 version)
    list(GET parts 2 checksum)
    set(crate_dir "${SCRATCH}/crates/${name}-${version}")
    if(NOT EXISTS "${crate_dir}/Cargo.toml")
        list(APPEND problems "${name} ${version}: cargo vendor did not write it")
        continue()
    endif()
    file(STRINGS "${crate_dir}/Cargo.toml" license_lines REGEX "^license = ")
    set(license "")
    foreach(line IN LISTS license_lines)
        if(line MATCHES "^license = \"([^\"]+)\"$")
            set(license "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    if(license STREQUAL "")
        list(APPEND problems "${name} ${version}: no SPDX licence in its Cargo.toml (read its licence file and decide)")
        continue()
    endif()
    nexus_cargo_vendor_license_error("${license}" bad)
    if(NOT bad STREQUAL "")
        list(APPEND problems "${name} ${version}: licence \"${license}\" names ${bad}")
    endif()
    list(APPEND rows "crate\t${name}\t${version}\t${checksum}\t${license}")
endforeach()
file(GLOB vendored RELATIVE "${SCRATCH}/crates" LIST_DIRECTORIES true "${SCRATCH}/crates/*")
list(LENGTH want want_count)
list(LENGTH vendored vendored_count)
if(NOT want_count EQUAL vendored_count)
    list(APPEND problems "cargo vendor wrote ${vendored_count} crates; the locks name ${want_count}")
endif()
if(problems)
    string(REPLACE ";" "\n" problems "${problems}")
    message(FATAL_ERROR "cargo_vendor_pack:\n${problems}")
endif()

# Packed in file-name order with one fixed time, so the same crates give the same tar.
file(GLOB_RECURSE files RELATIVE "${SCRATCH}" LIST_DIRECTORIES false "${SCRATCH}/crates/*")
list(SORT files)
string(REPLACE ";" "\n" file_list "${files}")
file(WRITE "${SCRATCH}/files.txt" "${file_list}\n")
set(archive "${root}/${NEXUS_CARGO_VENDOR_ARCHIVE_REL}")
file(MAKE_DIRECTORY "${root}/${NEXUS_CARGO_VENDOR_REL}")
file(REMOVE "${archive}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cJf "${archive}" --format=pax "--mtime=01 Jan 1980 00:00:00 GMT"
        --files-from=files.txt
    WORKING_DIRECTORY "${SCRATCH}"
    RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "cargo_vendor_pack: packing ${archive} failed (exit ${rc})")
endif()
file(SHA256 "${archive}" sha)
file(SIZE "${archive}" size)

set(manifest "${root}/${NEXUS_CARGO_VENDOR_REL}/MANIFEST.tsv")
string(REPLACE ";" "\n" rows "${rows}")
string(REPLACE ";" "\n#  " lock_names "${NEXUS_CARGO_VENDOR_LOCKS}")
file(WRITE "${manifest}"
    "# The crates in vendor/crates/crates.tar.xz (Git LFS): cargo vendor of every registry crate these lock files name,\n"
    "# for every platform:\n#  ${lock_names}\n"
    "# Written by cmake -P cmake/cargo_vendor_pack.cmake; never edited by hand. cargo_vendor_manifest_test checks it\n"
    "# against the lock files, and configure checks the archive against its SHA-256 (cmake/cargo_vendor.cmake).\n"
    "# archive <SHA-256> <bytes>, then crate <name> <version> <Cargo.lock checksum> <licence, from its Cargo.toml>.\n"
    "archive\t${sha}\t${size}\n"
    "${rows}\n")
file(REMOVE_RECURSE "${SCRATCH}")
message(STATUS "cargo_vendor_pack: ${want_count} crates, ${size} bytes, SHA-256 ${sha}")
