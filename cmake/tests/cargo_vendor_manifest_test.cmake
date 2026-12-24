# vendor/crates holds exactly the crates the Cargo.lock files lock (roadmap t-sp-later-crates):
#   - every Cargo.lock under app/, core/ and scripts/ is in NEXUS_CARGO_VENDOR_LOCKS (cmake/cargo_vendor.cmake);
#   - MANIFEST.tsv names each locked crates.io crate with its version and checksum, and nothing else;
#   - every crate's licence passes the list of licences that allow the sources to be redistributed;
#   - the archive checked out (or the Git LFS pointer in its place, as on CI) is the one MANIFEST.tsv names.
# Then planted inputs (made-up crates, in a scratch directory of its own) must each be refused by name, and the
# unpacking that configure does is run on made-up .crate files: a good one unpacks, and a .crate whose SHA-256 is not
# its Cargo.lock checksum, an archive with a file the manifest does not name, a .crate with an entry outside its
# directory and a .crate holding a link are each refused, leaving nothing unpacked.
# Runs with cmake -P: no cargo, no network, no compiler.

if(NOT DEFINED REPO_ROOT OR REPO_ROOT STREQUAL "")
    get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()
include("${REPO_ROOT}/cmake/cargo_vendor.cmake")

if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    set(scratch_parent "$ENV{TMPDIR}")
else()
    set(scratch_parent "${CMAKE_CURRENT_BINARY_DIR}")
endif()
nexus_cargo_vendor_make_scratch("${scratch_parent}" nexus-cargo-vendor-manifest-test scratch)

function(fail text)
    file(REMOVE_RECURSE "${scratch}")
    message(FATAL_ERROR "cargo_vendor_manifest_test: ${text}")
endfunction()

# 1. The real tree.
set(manifest "${REPO_ROOT}/vendor/crates/MANIFEST.tsv")
nexus_cargo_vendor_unlisted_locks("${REPO_ROOT}" unlisted)
if(NOT unlisted STREQUAL "")
    fail("the lock files and NEXUS_CARGO_VENDOR_LOCKS disagree:\n${unlisted}")
endif()
set(locks)
foreach(lock IN LISTS NEXUS_CARGO_VENDOR_LOCKS)
    list(APPEND locks "${REPO_ROOT}/${lock}")
endforeach()
nexus_cargo_vendor_compare("${manifest}" compare_error ${locks})
if(NOT compare_error STREQUAL "")
    fail("vendor/crates does not match the lock files:\n${compare_error}\n"
        "Write it again (needs crates.io once): cmake -P cmake/cargo_vendor_pack.cmake")
endif()
nexus_cargo_vendor_read_manifest("${manifest}" want_sha want_size crates licenses read_error)
nexus_cargo_vendor_archive_state("${REPO_ROOT}/${NEXUS_CARGO_VENDOR_ARCHIVE_REL}" state oid)
if(state STREQUAL "absent")
    fail("${NEXUS_CARGO_VENDOR_ARCHIVE_REL} is not in the checkout, not even as a Git LFS pointer")
elseif(state STREQUAL "pointer")
    if(NOT oid STREQUAL want_sha)
        fail("the Git LFS pointer names ${oid}; MANIFEST.tsv names ${want_sha}")
    endif()
    file(STRINGS "${REPO_ROOT}/${NEXUS_CARGO_VENDOR_ARCHIVE_REL}" size_line REGEX "^size [0-9]+$")
    if(NOT size_line STREQUAL "size ${want_size}")
        fail("the Git LFS pointer says ${size_line}; MANIFEST.tsv names ${want_size} bytes")
    endif()
    set(archive_said "its Git LFS pointer names the manifest's SHA-256")
else()
    file(SHA256 "${REPO_ROOT}/${NEXUS_CARGO_VENDOR_ARCHIVE_REL}" sha)
    if(NOT sha STREQUAL want_sha)
        fail("the archive's SHA-256 is ${sha}; MANIFEST.tsv names ${want_sha}")
    endif()
    set(archive_said "the archive's SHA-256 is the manifest's")
endif()
list(LENGTH crates crate_count)
message(STATUS "PASS (real tree): ${crate_count} crates match the lock files; ${archive_said}")

# 2. Planted inputs, each refused.
set(good_sum "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")
set(other_sum "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb")
set(io "registry+https://github.com/rust-lang/crates.io-index")
function(write_lock path)
    set(text "version = 4\n\n[[package]]\nname = \"made-up-app\"\nversion = \"0.1.0\"\ndependencies = [\n \"fictional-dep\",\n]\n")
    foreach(entry IN LISTS ARGN)
        string(REPLACE "|" ";" parts "${entry}")
        list(GET parts 0 name)
        list(GET parts 1 version)
        list(GET parts 2 source)
        list(GET parts 3 sum)
        string(APPEND text "\n[[package]]\nname = \"${name}\"\nversion = \"${version}\"\nsource = \"${source}\"\n")
        if(NOT sum STREQUAL "-")
            string(APPEND text "checksum = \"${sum}\"\n")
        endif()
    endforeach()
    file(WRITE "${path}" "${text}")
endfunction()
function(write_manifest path)
    set(text "# made-up\narchive\t${good_sum}\t10\n")
    foreach(row IN LISTS ARGN)
        string(REPLACE "|" "\t" row "${row}")
        string(APPEND text "crate\t${row}\n")
    endforeach()
    file(WRITE "${path}" "${text}")
endfunction()
function(expect_refused case_name want_text)
    nexus_cargo_vendor_compare("${scratch}/${case_name}/MANIFEST.tsv" err "${scratch}/${case_name}/Cargo.lock")
    if(err STREQUAL "")
        fail("planted ${case_name}: not refused")
    endif()
    string(FIND "${err}" "${want_text}" at)
    if(at EQUAL -1)
        fail("planted ${case_name}: refused without '${want_text}':\n${err}")
    endif()
    message(STATUS "PASS (planted ${case_name}): refused")
endfunction()

# 2a. Matching made-up inputs pass, so the refusals below are each for their one difference.
write_lock("${scratch}/match/Cargo.lock" "fictional-dep|1.2.3|${io}|${good_sum}")
write_manifest("${scratch}/match/MANIFEST.tsv" "fictional-dep|1.2.3|${good_sum}|MIT OR Apache-2.0")
nexus_cargo_vendor_compare("${scratch}/match/MANIFEST.tsv" err "${scratch}/match/Cargo.lock")
if(NOT err STREQUAL "")
    fail("planted match: refused:\n${err}")
endif()
message(STATUS "PASS (planted match): accepted")

# 2b. A lock updated without the archive: a crate locked that the manifest lacks.
write_lock("${scratch}/new-crate/Cargo.lock" "fictional-dep|1.2.3|${io}|${good_sum}" "fictional-new|0.4.0|${io}|${other_sum}")
write_manifest("${scratch}/new-crate/MANIFEST.tsv" "fictional-dep|1.2.3|${good_sum}|MIT")
expect_refused(new-crate "locked but not in the manifest: fictional-new 0.4.0")

# 2c. A version bumped in the lock but not in the archive.
write_lock("${scratch}/bumped/Cargo.lock" "fictional-dep|1.2.4|${io}|${other_sum}")
write_manifest("${scratch}/bumped/MANIFEST.tsv" "fictional-dep|1.2.3|${good_sum}|MIT")
expect_refused(bumped "in the manifest but in no Cargo.lock: fictional-dep 1.2.3")

# 2d. The same version with another checksum (a republished or tampered crate).
write_lock("${scratch}/checksum/Cargo.lock" "fictional-dep|1.2.3|${io}|${other_sum}")
write_manifest("${scratch}/checksum/MANIFEST.tsv" "fictional-dep|1.2.3|${good_sum}|MIT")
expect_refused(checksum "locked but not in the manifest: fictional-dep 1.2.3 ${other_sum}")

# 2e. A crate from git, which the archive cannot hold.
write_lock("${scratch}/git/Cargo.lock" "fictional-git|0.1.0|git+https://example.invalid/fictional#0123|-")
write_manifest("${scratch}/git/MANIFEST.tsv")
expect_refused(git "fictional-git 0.1.0 comes from git+https://example.invalid/fictional#0123, not crates.io")

# 2f. A licence that is not on the list.
write_lock("${scratch}/licence/Cargo.lock" "fictional-dep|1.2.3|${io}|${good_sum}")
write_manifest("${scratch}/licence/MANIFEST.tsv" "fictional-dep|1.2.3|${good_sum}|Fictional-Proprietary-1.0")
expect_refused(licence "does not pass: Fictional-Proprietary-1.0")

# 2g. Licence expressions: an OR passes when one alternative is on the list, an AND only when every part is.
foreach(pass_case "(MIT OR Apache-2.0) AND Unicode-3.0" "MIT/Apache-2.0" "Apache-2.0 / MIT"
        "Apache-2.0 WITH LLVM-exception OR MIT" "MIT OR Fictional-Proprietary-1.0"
        "(Fictional-Proprietary-1.0 OR MIT) AND Zlib")
    nexus_cargo_vendor_license_error("${pass_case}" err)
    if(NOT err STREQUAL "")
        fail("the licence expression ${pass_case} was refused: ${err}")
    endif()
endforeach()
nexus_cargo_vendor_license_error("MIT AND Fictional-Proprietary-1.0" err)
if(NOT err STREQUAL "Fictional-Proprietary-1.0")
    fail("MIT AND Fictional-Proprietary-1.0 was not refused for Fictional-Proprietary-1.0: '${err}'")
endif()
nexus_cargo_vendor_license_error("(Fictional-Proprietary-1.0 OR LGPL-2.1-or-later) AND MIT" err)
if(err STREQUAL "")
    fail("(Fictional-Proprietary-1.0 OR LGPL-2.1-or-later) AND MIT passed")
endif()
nexus_cargo_vendor_license_error("MPL-2.0" err)
if(NOT err STREQUAL "MPL-2.0")
    fail("MPL-2.0 alone was not refused: '${err}'")
endif()
message(STATUS "PASS (licence expressions): OR needs one, AND needs all")

# 2h. A Cargo.lock added under scripts/ without listing it, and a listed one removed.
file(WRITE "${scratch}/tree/scripts/fictional/Cargo.lock" "version = 4\n")
set(saved_locks "${NEXUS_CARGO_VENDOR_LOCKS}")
set(NEXUS_CARGO_VENDOR_LOCKS scripts/gone/Cargo.lock)
nexus_cargo_vendor_unlisted_locks("${scratch}/tree" unlisted)
set(NEXUS_CARGO_VENDOR_LOCKS "${saved_locks}")
if(NOT unlisted MATCHES "not listed: scripts/fictional/Cargo.lock" OR NOT unlisted MATCHES "listed but missing: scripts/gone/Cargo.lock")
    fail("planted unlisted lock: not both refused:\n${unlisted}")
endif()
message(STATUS "PASS (planted unlisted lock): refused")

# 2i. A Git LFS pointer is told from an archive.
file(WRITE "${scratch}/pointer.tar.xz" "version https://git-lfs.github.com/spec/v1\noid sha256:${good_sum}\nsize 10\n")
nexus_cargo_vendor_archive_state("${scratch}/pointer.tar.xz" st po)
if(NOT st STREQUAL "pointer" OR NOT po STREQUAL good_sum)
    fail("a Git LFS pointer read as ${st} ${po}")
endif()
file(WRITE "${scratch}/real.tar.xz" "not a pointer")
nexus_cargo_vendor_archive_state("${scratch}/real.tar.xz" st po)
if(NOT st STREQUAL "archive")
    fail("an archive read as ${st}")
endif()
message(STATUS "PASS (pointer or archive): told apart")

# 2j. Configure's unpacking, on made-up .crate files.
# Its Cargo.toml declares licence MIT, or holds crate_toml_extra after its [package] lines when that is set.
function(make_crate dir name version out_file)
    file(MAKE_DIRECTORY "${dir}/src/${name}-${version}/src")
    if(DEFINED crate_toml_extra)
        set(toml_rest "${crate_toml_extra}")
    else()
        set(toml_rest "license = \"MIT\"\n")
    endif()
    file(WRITE "${dir}/src/${name}-${version}/Cargo.toml"
        "[package]\nname = \"${name}\"\nversion = \"${version}\"\n${toml_rest}")
    file(WRITE "${dir}/src/${name}-${version}/src/lib.rs" "// made up\n")
    foreach(extra IN LISTS ARGN)
        file(WRITE "${dir}/src/${extra}" "outside\n")
    endforeach()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar czf "${dir}/${name}-${version}.crate" "${name}-${version}" ${ARGN}
        WORKING_DIRECTORY "${dir}/src" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        fail("could not make the made-up crate ${name} ${version}")
    endif()
    set(${out_file} "${dir}/${name}-${version}.crate" PARENT_SCOPE)
endfunction()
function(make_outer dir)
    file(MAKE_DIRECTORY "${dir}/outer/crates")
    set(names)
    foreach(f IN LISTS ARGN)
        get_filename_component(base "${f}" NAME)
        file(COPY_FILE "${f}" "${dir}/outer/crates/${base}")
        list(APPEND names "crates/${base}")
    endforeach()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${dir}/crates.tar" --format=gnutar ${names}
        WORKING_DIRECTORY "${dir}/outer" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        fail("could not make the made-up archive in ${dir}")
    endif()
endfunction()
function(expect_unpack_refused case_name dir want_text)
    nexus_cargo_vendor_unpack("${dir}/crates.tar" "${dir}/unpacked" err ${ARGN})
    if(err STREQUAL "")
        fail("planted ${case_name}: unpacked")
    endif()
    string(FIND "${err}" "${want_text}" at)
    if(at EQUAL -1)
        fail("planted ${case_name}: refused without '${want_text}':\n${err}")
    endif()
    if(EXISTS "${dir}/unpacked/crates")
        fail("planted ${case_name}: refused, but left ${dir}/unpacked/crates")
    endif()
    message(STATUS "PASS (planted ${case_name}): refused, nothing unpacked")
endfunction()

make_crate("${scratch}/u-good" fictional-dep 1.2.3 good_crate)
file(SHA256 "${good_crate}" good_crate_sum)
make_outer("${scratch}/u-good" "${good_crate}")
nexus_cargo_vendor_unpack("${scratch}/u-good/crates.tar" "${scratch}/u-good/unpacked" err
    "fictional-dep\t1.2.3\t${good_crate_sum}\tMIT")
if(NOT err STREQUAL "")
    fail("planted good .crate: refused:\n${err}")
endif()
file(READ "${scratch}/u-good/unpacked/crates/fictional-dep-1.2.3/.cargo-checksum.json" written)
if(NOT EXISTS "${scratch}/u-good/unpacked/crates/fictional-dep-1.2.3/src/lib.rs"
   OR NOT written STREQUAL "{\"files\":{},\"package\":\"${good_crate_sum}\"}")
    fail("planted good .crate: not unpacked with its checksum file: ${written}")
endif()
message(STATUS "PASS (planted good .crate): unpacked, with the checksum from Cargo.lock")

# A .crate whose bytes are not the ones Cargo.lock locks (altered sources, a rebuilt archive).
make_crate("${scratch}/u-sum" fictional-dep 1.2.3 sum_crate)
make_outer("${scratch}/u-sum" "${sum_crate}")
expect_unpack_refused(altered-crate "${scratch}/u-sum" "the .crate has SHA-256" "fictional-dep\t1.2.3\t${other_sum}\tMIT")

# An archive holding a file the manifest does not name.
make_crate("${scratch}/u-extra" fictional-dep 1.2.3 extra_crate)
file(SHA256 "${extra_crate}" extra_sum)
make_crate("${scratch}/u-extra" fictional-stowaway 0.1.0 stowaway_crate)
make_outer("${scratch}/u-extra" "${extra_crate}" "${stowaway_crate}")
expect_unpack_refused(extra-entry "${scratch}/u-extra" "the manifest does not name: crates/fictional-stowaway-0.1.0.crate"
    "fictional-dep\t1.2.3\t${extra_sum}\tMIT")

# A .crate with an entry outside its own directory.
make_crate("${scratch}/u-out" fictional-dep 1.2.3 out_crate stray.txt)
file(SHA256 "${out_crate}" out_sum)
make_outer("${scratch}/u-out" "${out_crate}")
expect_unpack_refused(outside-entry "${scratch}/u-out" "an entry outside fictional-dep-1.2.3/: stray.txt"
    "fictional-dep\t1.2.3\t${out_sum}\tMIT")

# A .crate holding a symbolic link (where the system can make one).
file(MAKE_DIRECTORY "${scratch}/u-link/src/fictional-dep-1.2.3")
file(CREATE_LINK "/etc" "${scratch}/u-link/src/fictional-dep-1.2.3/escape" RESULT link_rc SYMBOLIC)
if(link_rc EQUAL 0)
    make_crate("${scratch}/u-link" fictional-dep 1.2.3 link_crate)
    file(SHA256 "${link_crate}" link_sum)
    make_outer("${scratch}/u-link" "${link_crate}")
    expect_unpack_refused(symlink "${scratch}/u-link" "not a plain file or directory" "fictional-dep\t1.2.3\t${link_sum}\tMIT")
else()
    message(STATUS "planted symlink: this system made no symbolic link (${link_rc}), so that case did not run")
endif()

# A .crate with an entry that climbs out of its directory: <name>-<version>/../<file>. Without the ".." check,
# file(ARCHIVE_EXTRACT) writes it above the directory it unpacks into.
file(MAKE_DIRECTORY "${scratch}/u-dots/src")
file(WRITE "${scratch}/u-dots/src/climbed.txt" "outside\n")
make_crate("${scratch}/u-dots" fictional-dep 1.2.3 dots_crate "fictional-dep-1.2.3/../climbed.txt")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar tf "${dots_crate}" OUTPUT_VARIABLE dots_names RESULT_VARIABLE dots_rc)
string(FIND "${dots_names}" "fictional-dep-1.2.3/../climbed.txt" dots_at)
if(NOT dots_rc EQUAL 0 OR dots_at EQUAL -1)
    fail("planted ..: the made-up .crate does not hold the entry fictional-dep-1.2.3/../climbed.txt:\n${dots_names}")
endif()
file(SHA256 "${dots_crate}" dots_sum)
make_outer("${scratch}/u-dots" "${dots_crate}")
expect_unpack_refused(dot-dot-entry "${scratch}/u-dots" "an entry with an absolute name or a .. part: fictional-dep-1.2.3/../climbed.txt"
    "fictional-dep\t1.2.3\t${dots_sum}\tMIT")
if(EXISTS "${scratch}/u-dots/unpacked/climbed.txt" OR EXISTS "${scratch}/u-dots/unpacked/partial/climbed.txt")
    fail("planted ..: refused, but the climbing entry was written")
endif()

# A crate the manifest names that the archive does not hold.
make_crate("${scratch}/u-missing" fictional-dep 1.2.3 missing_crate)
file(SHA256 "${missing_crate}" missing_sum)
make_outer("${scratch}/u-missing" "${missing_crate}")
expect_unpack_refused(not-in-archive "${scratch}/u-missing" "fictional-absent 0.4.0: not in the archive"
    "fictional-dep\t1.2.3\t${missing_sum}\tMIT" "fictional-absent\t0.4.0\t${good_sum}\tMIT")

# A .crate with the right checksum whose own Cargo.toml declares another licence than the manifest's column.
set(crate_toml_extra "license = \"GPL-3.0-only\"\n")
make_crate("${scratch}/u-gpl" fictional-dep 1.2.3 gpl_crate)
unset(crate_toml_extra)
file(SHA256 "${gpl_crate}" gpl_sum)
make_outer("${scratch}/u-gpl" "${gpl_crate}")
expect_unpack_refused(licence-differs "${scratch}/u-gpl"
    "fictional-dep 1.2.3: its Cargo.toml declares licence \"GPL-3.0-only\", and the manifest says \"MIT\""
    "fictional-dep\t1.2.3\t${gpl_sum}\tMIT")

# A .crate whose Cargo.toml names a license-file, on no allow list.
set(crate_toml_extra "license = \"MIT\"\nlicense-file = \"LICENCE.txt\"\n")
make_crate("${scratch}/u-lfile" fictional-dep 1.2.3 lfile_crate)
unset(crate_toml_extra)
file(SHA256 "${lfile_crate}" lfile_sum)
make_outer("${scratch}/u-lfile" "${lfile_crate}")
expect_unpack_refused(licence-file "${scratch}/u-lfile" "fictional-dep-1.2.3: its Cargo.toml names a license-file"
    "fictional-dep\t1.2.3\t${lfile_sum}\tMIT")

# 2k. The licence a Cargo.toml declares is its [package] table's, as cargo reads it (configure and the pack both read
# it with this): never another table's, never one inside a multi-line string, and two are refused.
function(expect_toml case_name text want_license want_error)
    file(WRITE "${scratch}/toml/${case_name}.toml" "${text}")
    nexus_cargo_vendor_toml_license("${scratch}/toml/${case_name}.toml" "fictional-${case_name}" got err)
    if(want_error STREQUAL "")
        if(NOT err STREQUAL "" OR NOT got STREQUAL want_license)
            fail("toml ${case_name}: read '${got}' (error '${err}'), want '${want_license}'")
        endif()
    else()
        string(FIND "${err}" "${want_error}" at)
        if(at EQUAL -1)
            fail("toml ${case_name}: not refused with '${want_error}': read '${got}', error '${err}'")
        endif()
    endif()
    message(STATUS "PASS (toml ${case_name})")
endfunction()
file(MAKE_DIRECTORY "${scratch}/toml")
expect_toml(plain "[package]\nname = \"a\"\nlicense = \"MIT OR Apache-2.0\"\n\n[dependencies]\nb = \"1\"\n"
    "MIT OR Apache-2.0" "")
expect_toml(literal-and-strings
    "[package]\nname = \"a\"\ndescription = '''\nsays; [x] and \\ too\n'''\nlicense = 'Zlib' # a comment\nreadme = \"\"\"\none\n\"\"\"\n\n[[bin]]\nname = \"b\"\n"
    "Zlib" "")
expect_toml(package-after-other-table "[dependencies]\nb = \"1\"\n\n[package]\nname = \"a\"\nlicense = \"MIT\"\n" "MIT" "")
# The pack took the last `license =` of any table: a later table's licence is never the crate's.
expect_toml(second-table-licence
    "[package]\nname = \"a\"\nlicense = \"MIT\"\n\n[package.metadata.fictional]\nlicense = \"GPL-3.0-only\"\n" ""
    "2 licence lines, not one")
expect_toml(hidden-in-string
    "[package]\nname = \"a\"\ndescription = \"\"\"\nlicense = \"MIT\"\n\"\"\"\nlicense = \"GPL-3.0-only\"\n" ""
    "2 licence lines, not one")
expect_toml(only-in-string "[package]\nname = \"a\"\ndescription = \"\"\"\nlicense = \"MIT\"\n\"\"\"\n" "" "")
expect_toml(other-table-only "[package]\nname = \"a\"\n\n[badges]\nlicense = \"MIT\"\n" "" "")
expect_toml(two-package-tables "[package]\nname = \"a\"\nlicense = \"MIT\"\n[package]\nname = \"b\"\n" ""
    "2 [package] tables, not one")
expect_toml(dotted-package "package.license = \"MIT\"\n[package]\nname = \"a\"\n" ""
    "sets package keys outside a [package] table")
expect_toml(licence-file "[package]\nname = \"a\"\nlicense-file = \"LICENCE\"\n" "" "names a license-file")
set(NEXUS_CARGO_VENDOR_LICENSE_FILES_ALLOWED fictional-licence-file-allowed)
expect_toml(licence-file-allowed "[package]\nname = \"a\"\nlicense-file = \"LICENCE\"\n" "" "")
set(NEXUS_CARGO_VENDOR_LICENSE_FILES_ALLOWED)
expect_toml(unreadable "[package]\nname = \"a\"\nlicense = [\"MIT\"]\n" "" "licence line cannot be read")

file(REMOVE_RECURSE "${scratch}")
message(STATUS "cargo_vendor_manifest_test: all checks passed (1 real + 9 planted + 9 unpacking + 12 Cargo.toml licence reads)")
