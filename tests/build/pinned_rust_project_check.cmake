# build_unit_pinned_rust_project: cmake/policy.cmake configured as a runner's job would configure it, with a cargo and
# a rustc planted in the runner user's profile (.cargo/bin, where an earlier job of the same user can put them and
# where cmake/policy.cmake looks first off Windows), and the cargo commands it then makes read back
# (tests/build/pinned_rust_project). On a Windows runner none of them names the planted cargo or rustc, or anything
# looked for: each is PowerShell on .github/windows-rust-pinned.ps1 with the pinned directory, a kept CMakeCache.txt
# that names the planted ones changes nothing, and without NEXUS_PINNED_RUST the configure is refused. The planted
# files are never run: nothing is built. Files in WORK only; no network, no time, no sockets.
# Usage: cmake -DROOT=<repository> -DWORK=<folder for this test> -DGENERATOR=<generator> [-DMAKE_PROGRAM=<its program>]
#          -P pinned_rust_project_check.cmake
cmake_minimum_required(VERSION 3.28)
if(NOT ROOT OR NOT WORK OR NOT GENERATOR)
    message(FATAL_ERROR "pinned_rust_project:FAIL give -DROOT=<repository>, -DWORK=<folder for this test> and -DGENERATOR=<generator>")
endif()
file(REMOVE_RECURSE "${WORK}")
set(profile "${WORK}/profile")
set(path "${WORK}/path")
file(MAKE_DIRECTORY "${profile}/.cargo/bin" "${path}")
foreach(planted "${profile}/.cargo/bin/cargo" "${profile}/.cargo/bin/rustc" "${path}/pwsh")
    file(WRITE "${planted}" "#!/bin/sh\necho 'pinned_rust_project: a planted program was run' >&2\nexit 97\n")
    file(CHMOD "${planted}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
endforeach()
set(pinned "D:\\nexus-ci\\runner-1\\rust")

set(cases 0)
set(failures 0)
function(check what ok)
    math(EXPR cases "${cases} + 1")
    set(cases "${cases}" PARENT_SCOPE)
    if(NOT ok)
        math(EXPR failures "${failures} + 1")
        set(failures "${failures}" PARENT_SCOPE)
        message("pinned_rust_project: FAIL: ${what}")
    endif()
endfunction()
function(has what text part)
    string(FIND "${text}" "${part}" at)
    if(at GREATER -1)
        check("${what}" TRUE)
    else()
        check("${what}: '${part}' is not in '${text}'" FALSE)
    endif()
    set(cases "${cases}" PARENT_SCOPE)
    set(failures "${failures}" PARENT_SCOPE)
endfunction()
function(lacks what text part)
    string(FIND "${text}" "${part}" at)
    if(at LESS 0)
        check("${what}" TRUE)
    else()
        check("${what}: '${part}' is in '${text}'" FALSE)
    endif()
    set(cases "${cases}" PARENT_SCOPE)
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# One configure of the stand-in project as a runner's job: the profile is the planted one, the PATH starts with the
# planted PowerShell, and NEXUS_PINNED_RUST is `pinned_rust` (none when empty). The other arguments go to cmake.
# Gives the exit status, the error text and the commands it wrote (empty when it wrote none).
function(configure name pinned_rust result_out error_out commands_out)
    set(make_program)
    if(MAKE_PROGRAM)
        set(make_program "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    set(pinned_env --unset=NEXUS_PINNED_RUST)
    if(NOT pinned_rust STREQUAL "")
        set(pinned_env "NEXUS_PINNED_RUST=${pinned_rust}")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "HOME=${profile}" "USERPROFILE=${profile}" GITHUB_ACTIONS=true RUNNER_NAME=runner-1
            --unset=NEXUS_CARGO_TARGET_DIR --unset=NOVA_JOB_CORES ${pinned_env} "PATH=${path}:$ENV{PATH}"
            "${CMAKE_COMMAND}" -S "${ROOT}/tests/build/pinned_rust_project" -B "${WORK}/${name}" -G "${GENERATOR}" ${make_program}
            "-DREPOSITORY=${ROOT}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
    set(commands "")
    if(EXISTS "${WORK}/${name}/cargo-commands.txt")
        file(READ "${WORK}/${name}/cargo-commands.txt" commands)
    endif()
    set(${result_out} "${result}" PARENT_SCOPE)
    set(${error_out} "${error}" PARENT_SCOPE)
    set(${commands_out} "${commands}" PARENT_SCOPE)
endfunction()

function(configured what result error)
    if(result EQUAL 0)
        check("${what}" TRUE)
    else()
        check("${what}: the configure exited ${result}: ${error}" FALSE)
    endif()
    set(cases "${cases}" PARENT_SCOPE)
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# Off Windows a runner builds with the cargo it finds, the profile's first: the planted one is taken, which shows the
# cases below are planted where the lookup looks.
configure(elsewhere "${pinned}" result error commands)
configured("a runner that is not Windows configures" "${result}" "${error}")
has("off Windows a runner's cargo is the one in its profile" "${commands}" "${profile}/.cargo/bin/cargo;build;--release")
has("off Windows a runner's rustc is the one beside that cargo" "${commands}" "RUSTC=${profile}/.cargo/bin/rustc")
lacks("off Windows nothing goes through the pinned script" "${commands}" "windows-rust-pinned.ps1")

# A Windows runner, the same profile: every cargo command is PowerShell on the script, with the pinned directory.
set(through "${path}/pwsh;-NoLogo;-NoProfile;-NonInteractive;-File;${ROOT}/.github/windows-rust-pinned.ps1;-Dir;D:/nexus-ci/runner-1/rust;-Cargo")
configure(windows "${pinned}" result error commands -DSTAND_FOR_WINDOWS=ON)
configured("a Windows runner with NEXUS_PINNED_RUST configures" "${result}" "${error}")
lacks("a Windows runner's commands name nothing planted in the profile's .cargo" "${commands}" "${profile}/.cargo")
lacks("a Windows runner's commands name no rustc of their own" "${commands}" "RUSTC=")
has("a Windows runner's build is the script's" "${commands}" "${through};build,--release,--locked,--manifest-path,${ROOT}/policy/native/Cargo.toml,--target-dir,")
has("a Windows runner's build of the crate's tests is the script's" "${commands}" "${through};test,--release,--locked,--lib,--no-run,--manifest-path,")
has("a Windows runner's run of the crate's tests is the script's" "${commands}" "${through};test,--release,--locked,--lib,--manifest-path,")
string(REGEX MATCHALL "-Cargo" through_script "${commands}")
list(LENGTH through_script count)
string(REGEX MATCHALL "--release" cargo_runs "${commands}")
list(LENGTH cargo_runs runs)
if(count EQUAL 3 AND runs EQUAL 3)
    check("each of a Windows runner's three cargo runs goes through the script" TRUE)
else()
    check("each of a Windows runner's three cargo runs goes through the script: ${count} of ${runs} do, in '${commands}'" FALSE)
endif()
set(pinned_commands "${commands}")

# The build directory is kept between jobs, and so is its CMakeCache.txt: one that names the planted cargo, rustc and
# PowerShell, and a search path that holds them, changes nothing.
file(WRITE "${profile}/.cargo/bin/pwsh" "#!/bin/sh\nexit 97\n")
file(CHMOD "${profile}/.cargo/bin/pwsh" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
configure(windows "${pinned}" result error commands -DSTAND_FOR_WINDOWS=ON "-DNEXUS_CARGO=${profile}/.cargo/bin/cargo"
    "-DNEXUS_RUSTC=${profile}/.cargo/bin/rustc" "-Dpolicy_pwsh=${profile}/.cargo/bin/pwsh" "-DCMAKE_PROGRAM_PATH=${profile}/.cargo/bin")
configured("a Windows runner configures over a kept cache that names planted programs" "${result}" "${error}")
if(commands STREQUAL pinned_commands AND NOT commands STREQUAL "")
    check("a kept cache that names a planted cargo, rustc and PowerShell changes no command" TRUE)
else()
    check("a kept cache that names a planted cargo, rustc and PowerShell changes no command: '${commands}'" FALSE)
endif()
file(STRINGS "${WORK}/windows/CMakeCache.txt" cached REGEX "^(NEXUS_CARGO|NEXUS_RUSTC|policy_pwsh|CMAKE_PROGRAM_PATH)[:=]")
list(LENGTH cached count)
if(count GREATER 0)
    check("the kept cache does name them (${cached})" TRUE)
else()
    check("the kept cache does name them: it names none, so the case above plants nothing" FALSE)
endif()

# A Windows runner with no NEXUS_PINNED_RUST: refused, with the planted cargo there to be taken.
configure(unpinned "" result error commands -DSTAND_FOR_WINDOWS=ON)
if(result EQUAL 0)
    check("a Windows runner with no NEXUS_PINNED_RUST is refused: it configured, with '${commands}'" FALSE)
else()
    check("a Windows runner with no NEXUS_PINNED_RUST is refused" TRUE)
endif()
has("the refusal says what is missing" "${error}" "NEXUS_PINNED_RUST is not set")
if(commands STREQUAL "")
    check("the refused configure makes no cargo command" TRUE)
else()
    check("the refused configure makes no cargo command: '${commands}'" FALSE)
endif()

if(NOT failures EQUAL 0)
    message(FATAL_ERROR "pinned_rust_project:FAIL ${failures} of ${cases} cases failed")
endif()
message("pinned_rust_project: ${cases} cases, 0 failures")
