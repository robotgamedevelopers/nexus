# build_functional_bundle_sign_order: a signed bundle's files are in it, final, before its signing
# (cmake/bundle_resources.cmake). A probe bundle, its files put in by nexus_bundle_resources and signed after its link as
# Nexus.app is (cmake/package_client_module.cmake), built from nothing by a parallel build: it passes codesign --verify
# --deep --strict and holds every file as its source has it; a changed file relinks and re-signs it; a signed bundle
# given a MACOSX_PACKAGE_LOCATION source (the rule that let Unix Makefiles copy the icon while codesign hashed it) is
# refused at configure time, deferred and at once.
#
#   cmake -DROOT=<source dir> -DWORK=<scratch dir> [-DC_COMPILER=<cc>] [-DJOBS=<n>] -P bundle_sign_order_check.cmake
#
# Unix Makefiles always (the generator that raced, and CMake's default on macOS); Ninja too when it is on PATH. Every
# command has a bound; a failure says which case and what it saw.
cmake_minimum_required(VERSION 3.20)
foreach(v ROOT WORK)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${v} is not set")
    endif()
endforeach()
if(NOT DEFINED JOBS OR "${JOBS}" STREQUAL "")
    set(JOBS 16)
endif()

file(REMOVE_RECURSE "${WORK}")
set(src "${WORK}/src")
file(MAKE_DIRECTORY "${src}")
file(WRITE "${src}/main.c" "int main(void) { return 0; }\n")
file(WRITE "${src}/a.star" "a = 1\n")
file(WRITE "${src}/b.star" "b = 2\n")
# The icon that raced was 1.2 MB; a larger one keeps a copy in flight longer, as a slow disk would.
execute_process(COMMAND /bin/dd if=/dev/urandom "of=${src}/big.icns" bs=1048576 count=8
    RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err TIMEOUT 30)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL could not write the probe's icon: ${err}")
endif()
file(WRITE "${src}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.20)
project(bundle_sign_probe LANGUAGES ${PROBE_LANGUAGES})
include("${NEXUS_ROOT}/cmake/bundle_resources.cmake")
add_executable(probe MACOSX_BUNDLE main.c)
set_target_properties(probe PROPERTIES OUTPUT_NAME Probe)
if(PROBE_MODE STREQUAL "resources")
    nexus_bundle_resources(probe Resources "${CMAKE_CURRENT_SOURCE_DIR}/big.icns")
    nexus_bundle_resources(probe Resources/scripts/views a.star b.star)
    nexus_check_signed_bundle(probe)
    add_custom_command(TARGET probe POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - --timestamp=none "$<TARGET_BUNDLE_DIR:probe>" VERBATIM)
elseif(PROBE_MODE STREQUAL "packaged_deferred")
    # The source is added after the check is asked for: the check runs once the whole project is read.
    nexus_check_signed_bundle(probe)
    set_source_files_properties(big.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(probe PRIVATE big.icns)
elseif(PROBE_MODE STREQUAL "packaged_now")
    set_source_files_properties(big.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(probe PRIVATE big.icns)
    nexus_check_signed_bundle(probe NOW)
else()
    message(FATAL_ERROR "no PROBE_MODE")
endif()
]=])

function(probe_run case)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 120)
    set(probe_rc "${rc}" PARENT_SCOPE)
    set(probe_out "${out}\n${err}" PARENT_SCOPE)
endfunction()

function(probe_configure case dir generator mode languages)
    set(cc_args "")
    if(DEFINED C_COMPILER AND NOT "${C_COMPILER}" STREQUAL "")
        set(cc_args "-DCMAKE_C_COMPILER=${C_COMPILER}")
    endif()
    probe_run(${case} "${CMAKE_COMMAND}" -S "${src}" -B "${dir}" -G "${generator}" ${cc_args}
        "-DNEXUS_ROOT=${ROOT}" "-DPROBE_MODE=${mode}" "-DPROBE_LANGUAGES=${languages}")
    set(probe_rc "${probe_rc}" PARENT_SCOPE)
    set(probe_out "${probe_out}" PARENT_SCOPE)
endfunction()

function(probe_check_bundle case dir)
    set(app "${dir}/Probe.app")
    execute_process(COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2 "${app}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${case}: codesign --verify --deep --strict refused "
            "the bundle (${rc}):\n${out}${err}")
    endif()
    foreach(pair "big.icns|Resources/big.icns" "a.star|Resources/scripts/views/a.star"
            "b.star|Resources/scripts/views/b.star")
        string(REPLACE "|" ";" pair "${pair}")
        list(GET pair 0 from)
        list(GET pair 1 to)
        if(NOT EXISTS "${app}/Contents/${to}")
            message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${case}: the bundle has no Contents/${to}")
        endif()
        file(SHA256 "${src}/${from}" want)
        file(SHA256 "${app}/Contents/${to}" have)
        if(NOT want STREQUAL have)
            message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${case}: Contents/${to} is not its source "
                "(${have}, want ${want})")
        endif()
    endforeach()
endfunction()

# The refusals: a configure alone, no compiler needed.
foreach(mode packaged_deferred packaged_now)
    probe_configure(${mode} "${WORK}/${mode}" "Unix Makefiles" ${mode} NONE)
    if(probe_rc EQUAL 0)
        message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${mode}: a signed bundle with a MACOSX_PACKAGE_LOCATION "
            "source configured:\n${probe_out}")
    endif()
    # CMake wraps a message's lines: read it as one line.
    string(REGEX REPLACE "[ \t\r\n]+" " " flat "${probe_out}")
    if(NOT flat MATCHES "big\\.icns is a MACOSX_PACKAGE_LOCATION source of the signed bundle probe")
        message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${mode}: the configure failed, but not by the "
            "bundle-source refusal:\n${probe_out}")
    endif()
    message(STATUS "build_functional_bundle_sign_order: ${mode} refused at configure time")
endforeach()

set(generators "Unix Makefiles")
find_program(probe_ninja ninja)
if(probe_ninja)
    list(APPEND generators Ninja)
else()
    message(STATUS "build_functional_bundle_sign_order: no ninja on PATH; Unix Makefiles alone")
endif()

foreach(generator IN LISTS generators)
    string(REPLACE " " "_" slug "${generator}")
    set(dir "${WORK}/build_${slug}")
    probe_configure(${slug} "${dir}" "${generator}" resources C)
    if(NOT probe_rc EQUAL 0)
        message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${generator}: configure failed:\n${probe_out}")
    endif()
    probe_run(${slug} "${CMAKE_COMMAND}" --build "${dir}" --parallel ${JOBS})
    if(NOT probe_rc EQUAL 0)
        message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${generator}: the fresh build failed:\n${probe_out}")
    endif()
    probe_check_bundle("${generator} fresh -j${JOBS}" "${dir}")

    # A changed icon (and a changed script) relinks the program and re-signs the bundle over the new files. Without
    # the files in LINK_DEPENDS nothing relinks and the bundle keeps the old icon, which the comparison sees. The
    # pause puts the change in a later second than the build's outputs, for a make that reads whole seconds.
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 1.1 TIMEOUT 10)
    file(APPEND "${src}/big.icns" "changed")
    file(APPEND "${src}/b.star" "c = 3\n")
    probe_run(${slug} "${CMAKE_COMMAND}" --build "${dir}" --parallel ${JOBS})
    if(NOT probe_rc EQUAL 0)
        message(FATAL_ERROR "build_functional_bundle_sign_order:FAIL ${generator}: the rebuild failed:\n${probe_out}")
    endif()
    probe_check_bundle("${generator} after a changed icon and script" "${dir}")
    message(STATUS "build_functional_bundle_sign_order: ${generator}: fresh -j${JOBS} build and rebuild verify")
endforeach()

message(STATUS "build_functional_bundle_sign_order:PASS")
