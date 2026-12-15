# build_unit_deploy_ios_gate: the server deploy (tools/nexus-deploy-main) installs tools/nexus-ios-gate into
# ~/.local/bin, where the iPhone keys in authorized_keys run it; without that a gate fix never reached them. Checked by
# running the script's own install_ios_gate block (cut out between its BEGIN and END lines) against a temp HOME:
#   1. first install: the file is there, mode 0755, byte-equal, no .prev, no temp file left;
#   2. a changed gate replaces it, and the previous bytes are kept as nexus-ios-gate.prev;
#   3. the same gate again changes nothing and leaves .prev as it was;
#   4. a failing copy (bin dir not writable) returns nonzero with a named `deploy:` line and the old gate intact;
#   5. a missing source fails loud;
#   6. a directory where the gate goes, a symlinked target and a symlinked .prev are each refused, changing nothing and
#      never written through (the link's destination keeps its bytes);
#   7. the script calls the block, and before the server install, so a gate failure leaves the server untouched.
#   cmake -DROOT=<repository> -DWORK=<empty folder> [-DPLANT=no-backup] -P deploy_ios_gate_check.cmake
# PLANT=no-backup drops the backup step, and the check must go red (build_unit_deploy_ios_gate_detects_no_backup).
# Pure: files in WORK only, no network, no time, no sockets; never the real ~/.local/bin.
cmake_minimum_required(VERSION 3.28)
if(NOT ROOT OR NOT WORK)
    message(FATAL_ERROR "deploy_ios_gate:FAIL give -DROOT=<repository> and -DWORK=<folder for this test>")
endif()
find_program(BASH bash)
if(NOT BASH)
    message(FATAL_ERROR "deploy_ios_gate:FAIL this check needs bash")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

set(script "${ROOT}/tools/nexus-deploy-main")
file(READ "${script}" text)
set(failures 0)
function(expect what)
    if(NOT (${ARGN}))
        message(STATUS "deploy_ios_gate: not as expected: ${what}")
        math(EXPR n "${failures} + 1")
        set(failures ${n} PARENT_SCOPE)
    endif()
endfunction()

string(REGEX MATCH "# BEGIN install_ios_gate[^\n]*\n.*\n# END install_ios_gate[^\n]*\n" block "${text}")
string(LENGTH "${block}" block_length)
expect("tools/nexus-deploy-main has an install_ios_gate block" block_length GREATER 0)
if(PLANT STREQUAL "no-backup")
    string(REPLACE ".prev\"" ".prev.x\"" block "${block}")
    string(REGEX REPLACE "cp -p \"\\$to\" \"\\$to\\.prev\\.x\"" "true" block "${block}")
endif()
file(WRITE "${WORK}/block.sh" "${block}")
file(WRITE "${WORK}/run.sh" [=[#!/bin/bash
set -euo pipefail
source "$WORK/block.sh"
install_ios_gate "$GATE" "$HOME/.local/bin"
]=])

set(home "${WORK}/home")
set(bin "${home}/.local/bin")
set(gate "${WORK}/gate")
function(install_gate src out_rc out_text)
    execute_process(COMMAND ${CMAKE_COMMAND} -E env "HOME=${home}" "WORK=${WORK}" "GATE=${src}" ${BASH} "${WORK}/run.sh"
        RESULT_VARIABLE rc OUTPUT_VARIABLE o ERROR_VARIABLE e)
    set(${out_rc} "${rc}" PARENT_SCOPE)
    set(${out_text} "${o}${e}" PARENT_SCOPE)
endfunction()
function(mode_of path out)
    execute_process(COMMAND ${BASH} -c "stat -c %a '${path}' 2>/dev/null || stat -f %Lp '${path}'" OUTPUT_VARIABLE m OUTPUT_STRIP_TRAILING_WHITESPACE)
    set(${out} "${m}" PARENT_SCOPE)
endfunction()

# 1. first install (bin dir does not exist yet)
file(WRITE "${gate}" "#!/bin/sh\necho gate one\n")
file(CHMOD "${gate}" PERMISSIONS OWNER_READ OWNER_WRITE)
install_gate("${gate}" rc text)
expect("1: exit 0 (exit ${rc}: ${text})" rc EQUAL 0)
expect("1: installed" EXISTS "${bin}/nexus-ios-gate")
file(READ "${bin}/nexus-ios-gate" got)
expect("1: bytes equal" got STREQUAL "#!/bin/sh\necho gate one\n")
mode_of("${bin}/nexus-ios-gate" mode)
expect("1: mode 755 (${mode})" mode STREQUAL "755")
expect("1: no .prev on a first install" NOT EXISTS "${bin}/nexus-ios-gate.prev")
file(GLOB leftovers "${bin}/.nexus-ios-gate.*")
list(LENGTH leftovers nleft)
expect("1: no temp file left (${leftovers})" nleft EQUAL 0)

# 2. a changed gate replaces it, backup kept
file(WRITE "${gate}" "#!/bin/sh\necho gate two\n")
install_gate("${gate}" rc text)
expect("2: exit 0 (exit ${rc}: ${text})" rc EQUAL 0)
file(READ "${bin}/nexus-ios-gate" got)
expect("2: new bytes" got STREQUAL "#!/bin/sh\necho gate two\n")
expect("2: .prev exists" EXISTS "${bin}/nexus-ios-gate.prev")
if(EXISTS "${bin}/nexus-ios-gate.prev")
    file(READ "${bin}/nexus-ios-gate.prev" prev)
    expect("2: .prev holds the previous bytes" prev STREQUAL "#!/bin/sh\necho gate one\n")
endif()
mode_of("${bin}/nexus-ios-gate" mode)
expect("2: mode 755 (${mode})" mode STREQUAL "755")
file(GLOB leftovers "${bin}/.nexus-ios-gate.*")
list(LENGTH leftovers nleft)
expect("2: no temp file left" nleft EQUAL 0)

# 3. the same gate again: .prev is not overwritten with the current bytes
install_gate("${gate}" rc text)
expect("3: exit 0 (exit ${rc}: ${text})" rc EQUAL 0)
if(EXISTS "${bin}/nexus-ios-gate.prev")
    file(READ "${bin}/nexus-ios-gate.prev" prev)
    expect("3: .prev still the first version" prev STREQUAL "#!/bin/sh\necho gate one\n")
endif()

# 4. a failing copy: the bin dir cannot be written
file(WRITE "${gate}" "#!/bin/sh\necho gate three\n")
file(CHMOD "${bin}" PERMISSIONS OWNER_READ OWNER_EXECUTE)
execute_process(COMMAND ${BASH} -c "[ -w '${bin}' ]" RESULT_VARIABLE writable)
if(writable EQUAL 0)
    message(STATUS "deploy_ios_gate: case 4 skipped (the directory stays writable, running as root)")
else()
    install_gate("${gate}" rc text)
    expect("4: a failed copy fails the install" NOT rc EQUAL 0)
    expect("4: a named deploy: line (${text})" text MATCHES "deploy: nexus-ios-gate: ")
    file(READ "${bin}/nexus-ios-gate" got)
    expect("4: the old gate is intact" got STREQUAL "#!/bin/sh\necho gate two\n")
endif()
file(CHMOD "${bin}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)

# 5. a missing source
install_gate("${WORK}/nope" rc text)
expect("5: a missing source fails" NOT rc EQUAL 0)
expect("5: it is named (${text})" text MATCHES "deploy: nexus-ios-gate: [^\n]*nope is missing")

# 6. a directory, a symlinked target, a symlinked .prev: refused, nothing written through
file(WRITE "${gate}" "#!/bin/sh\necho gate four\n")
file(WRITE "${WORK}/victim" "victim\n")
file(READ "${bin}/nexus-ios-gate" keep)
set(keepprev "")
set(have_prev 0)
if(EXISTS "${bin}/nexus-ios-gate.prev")
    file(READ "${bin}/nexus-ios-gate.prev" keepprev)
    set(have_prev 1)
endif()
# 6a. .prev is a symlink (to the victim)
file(REMOVE "${bin}/nexus-ios-gate.prev")
file(CREATE_LINK "${WORK}/victim" "${bin}/nexus-ios-gate.prev" SYMBOLIC)
install_gate("${gate}" rc text)
expect("6a: a symlinked .prev is refused (exit ${rc})" NOT rc EQUAL 0)
expect("6a: named (${text})" text MATCHES "deploy: nexus-ios-gate: [^\n]*nexus-ios-gate.prev is a symlink")
file(READ "${WORK}/victim" v)
expect("6a: the link's destination is untouched" v STREQUAL "victim\n")
file(READ "${bin}/nexus-ios-gate" got)
expect("6a: the installed gate is unchanged" got STREQUAL "${keep}")
file(REMOVE "${bin}/nexus-ios-gate.prev")
if(have_prev)
    file(WRITE "${bin}/nexus-ios-gate.prev" "${keepprev}")
endif()
# 6b. the target is a symlink (to the victim)
file(REMOVE "${bin}/nexus-ios-gate")
file(CREATE_LINK "${WORK}/victim" "${bin}/nexus-ios-gate" SYMBOLIC)
install_gate("${gate}" rc text)
expect("6b: a symlinked target is refused (exit ${rc})" NOT rc EQUAL 0)
expect("6b: named (${text})" text MATCHES "deploy: nexus-ios-gate: [^\n]*nexus-ios-gate is a symlink")
file(READ "${WORK}/victim" v)
expect("6b: the link's destination is untouched" v STREQUAL "victim\n")
file(REMOVE "${bin}/nexus-ios-gate")
# 6c. the target is a directory
file(MAKE_DIRECTORY "${bin}/nexus-ios-gate")
install_gate("${gate}" rc text)
expect("6c: a directory target is refused (exit ${rc})" NOT rc EQUAL 0)
expect("6c: named (${text})" text MATCHES "deploy: nexus-ios-gate: [^\n]*not a regular file")
expect("6c: still a directory" IS_DIRECTORY "${bin}/nexus-ios-gate")
file(GLOB leftovers "${bin}/.nexus-ios-gate.*")
list(LENGTH leftovers nleft)
expect("6c: no temp file left" nleft EQUAL 0)

# 7. the script calls the block, and before the server install
file(READ "${script}" whole)
string(FIND "${whole}" "install_ios_gate tools/nexus-ios-gate ~/.local/bin || exit 1" at)
expect("7: the deploy script calls install_ios_gate" NOT at EQUAL -1)
string(FIND "${whole}" "\"$N\" server install \"$H\"" server_at)
expect("7: the server install is there" NOT server_at EQUAL -1)
expect("7: the gate is installed before the server (${at} < ${server_at})" at LESS server_at)

if(failures)
    message(FATAL_ERROR "deploy_ios_gate:FAIL ${failures} case(s) not as expected")
endif()
message(STATUS "deploy_ios_gate:OK")
