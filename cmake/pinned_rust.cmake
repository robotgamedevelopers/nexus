# Rust on a fleet Windows runner: only the toolchain whose sha256s are pinned in .github/windows-rust-pinned.ps1, and
# only through that script's guard, which checks every file of it in the process that starts cargo and holds them
# while cargo runs (the script says how). The jobs of a machine's runners share one Windows user, so nothing is looked
# for: a cargo or rustc in the runner user's profile, on the PATH or in a kept CMakeCache.txt is one an earlier job
# could have put there. cmake/policy.cmake asks here for every cargo command it makes;
# tests/build/pinned_rust_check.cmake holds both rules to their cases.

# Where the pinned Rust is, for a configure on a fleet Windows runner (`windows`: CMAKE_HOST_WIN32; `runner`: the
# job's GITHUB_ACTIONS and RUNNER_NAME are set), from the job's NEXUS_PINNED_RUST (`pinned`), which
# .github/actions/windows-build sets to the directory it gave the script. Anywhere else `out` is empty and Rust is
# the machine's own. On a runner a missing or unusable NEXUS_PINNED_RUST is refused, in `error`: there is no other
# Rust for a Windows job to fall back on.
function(nexus_pinned_rust_dir windows runner pinned out error)
    set(${out} "" PARENT_SCOPE)
    set(${error} "" PARENT_SCOPE)
    if(NOT windows OR NOT runner)
        return()
    endif()
    if(pinned STREQUAL "")
        string(CONCAT why "a Windows runner builds Rust only with the toolchain pinned in "
            ".github/windows-rust-pinned.ps1, and NEXUS_PINNED_RUST is not set: run that script with -Dir first, and "
            "set NEXUS_PINNED_RUST to the directory (.github/actions/windows-build does both)")
        set(${error} "${why}" PARENT_SCOPE)
        return()
    endif()
    if(NOT pinned MATCHES "^[A-Za-z]:[\\/]")
        set(${error} "NEXUS_PINNED_RUST is '${pinned}', not an absolute path on a drive" PARENT_SCOPE)
        return()
    endif()
    if(pinned MATCHES "[,;]")
        string(CONCAT why "NEXUS_PINNED_RUST is '${pinned}', and a path with a comma or a semicolon cannot be "
            "handed to the script")
        set(${error} "${why}" PARENT_SCOPE)
        return()
    endif()
    string(REPLACE "\\" "/" dir "${pinned}")
    set(${out} "${dir}" PARENT_SCOPE)
endfunction()

# The command that runs the pinned cargo with the arguments after `error`: PowerShell (`pwsh`) on the script, which
# checks and holds the toolchain in `dir`, then starts its cargo by absolute path. The arguments go as one, joined
# with commas, since `pwsh -File` takes an argument that starts with a dash (--release) for a parameter of its own;
# an argument with a comma in it, or a first one that starts with a dash, is refused, in `error`.
function(nexus_pinned_cargo pwsh script dir out error)
    set(${out} "" PARENT_SCOPE)
    set(${error} "" PARENT_SCOPE)
    if("${ARGN}" STREQUAL "")
        set(${error} "no arguments for the pinned cargo" PARENT_SCOPE)
        return()
    endif()
    foreach(argument IN LISTS ARGN)
        if(argument MATCHES "," OR argument STREQUAL "")
            string(CONCAT why "the cargo argument '${argument}' is empty or has a comma, and the pinned cargo's "
                "arguments are handed to .github/windows-rust-pinned.ps1 joined with commas")
            set(${error} "${why}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    list(JOIN ARGN "," joined)
    if(joined MATCHES "^-")
        string(CONCAT why "the pinned cargo's arguments start with '${ARGV5}', not a cargo command: pwsh -File would "
            "take them for a parameter of .github/windows-rust-pinned.ps1")
        set(${error} "${why}" PARENT_SCOPE)
        return()
    endif()
    set(${out} "${pwsh}" -NoLogo -NoProfile -NonInteractive -File "${script}" -Dir "${dir}" -Cargo "${joined}"
        PARENT_SCOPE)
endfunction()
