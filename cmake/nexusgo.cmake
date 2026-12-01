# The Go half of the one program (tools/nexusgo, docs/builds.md "One program"): every Go helper (tools/reserve and the
# rest) in one Go c-archive, libnexusgo.a, linked into nexus, so one Go runtime serves them all and bin/ holds no Go
# program of its own; bin/nexus-<verb> is a link to nexus (CMakeLists.txt). Built with the machine's Go (GOTOOLCHAIN=local,
# as the helpers always were) and cgo, by the C compiler nexus is built with, for each architecture nexus is (macOS:
# CMAKE_OSX_ARCHITECTURES, joined by lipo; else the host's). Defines the imported target nexus_go (link it, and add a
# dependency on nexus_go_archive) and NEXUS_GO.
#
# A second Go c-archive in the same program would bring a second Go runtime, which collides with the first: the
# Tailscale shim (src/tailscale, NEXUS_TAILSCALE) joins this archive as a package when nexus links it, never as its own.

find_program(NEXUS_GO go HINTS "$ENV{HOME}/sdk/bin" REQUIRED)
find_package(Threads REQUIRED)

set(nexus_go_source ${CMAKE_CURRENT_LIST_DIR}/../tools)
get_filename_component(nexus_go_source "${nexus_go_source}" ABSOLUTE)
set(nexus_go_out ${CMAKE_BINARY_DIR}/nexusgo)
file(MAKE_DIRECTORY ${nexus_go_out})
# Every module the archive builds from: the dispatch (nexusgo), what a helper knows of the program (program), the
# shared grants (capabilities), and the helpers.
file(GLOB_RECURSE nexus_go_inputs CONFIGURE_DEPENDS
    ${nexus_go_source}/*.go ${nexus_go_source}/*/go.mod ${nexus_go_source}/*/go.sum ${nexus_go_source}/*/*.sql
    ${nexus_go_source}/*/*.tmpl ${nexus_go_source}/*/assets/*)

if(APPLE)
    set(nexus_go_archs ${CMAKE_OSX_ARCHITECTURES})
    if(NOT nexus_go_archs)
        set(nexus_go_archs ${CMAKE_HOST_SYSTEM_PROCESSOR})
    endif()
else()
    set(nexus_go_archs ${CMAKE_SYSTEM_PROCESSOR})
endif()

set(nexus_go_archives)
foreach(arch ${nexus_go_archs})
    if(arch STREQUAL "arm64" OR arch STREQUAL "aarch64")
        set(goarch arm64)
    elseif(arch STREQUAL "x86_64" OR arch STREQUAL "amd64")
        set(goarch amd64)
    else()
        message(FATAL_ERROR "nexus: the Go helpers build for arm64 and x86_64, not ${arch}")
    endif()
    set(flags "")
    if(APPLE)
        # The architecture, and the oldest macOS the build runs on, so that the linker never meets an object built for
        # a newer one.
        set(flags "-arch ${arch} -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
        if(CMAKE_OSX_SYSROOT)
            string(APPEND flags " -isysroot ${CMAKE_OSX_SYSROOT}")
        endif()
        set(goos darwin)
    else()
        set(goos linux)
    endif()
    set(archive ${nexus_go_out}/libnexusgo-${arch}.a)
    add_custom_command(OUTPUT ${archive}
        COMMAND ${CMAKE_COMMAND} -E env GOTOOLCHAIN=local GOWORK=off CGO_ENABLED=1 GOOS=${goos} GOARCH=${goarch}
            "CC=\"${CMAKE_C_COMPILER}\"" "CGO_CFLAGS=-O2 ${flags}" "CGO_LDFLAGS=${flags}"
            ${NEXUS_GO} build -trimpath -buildvcs=false -buildmode=c-archive -o ${archive} .
        DEPENDS ${nexus_go_inputs}
        WORKING_DIRECTORY ${nexus_go_source}/nexusgo
        COMMENT "Building the Go helpers into one c-archive (libnexusgo.a, ${arch})"
        VERBATIM)
    list(APPEND nexus_go_archives ${archive})
endforeach()

set(nexus_go_joined ${nexus_go_out}/libnexusgo.a)
list(LENGTH nexus_go_archives nexus_go_count)
if(nexus_go_count GREATER 1)
    add_custom_command(OUTPUT ${nexus_go_joined}
        COMMAND lipo -create ${nexus_go_archives} -output ${nexus_go_joined}
        DEPENDS ${nexus_go_archives}
        COMMENT "Joining the Go helpers' architectures (libnexusgo.a, lipo)"
        VERBATIM)
else()
    add_custom_command(OUTPUT ${nexus_go_joined}
        COMMAND ${CMAKE_COMMAND} -E copy ${nexus_go_archives} ${nexus_go_joined}
        DEPENDS ${nexus_go_archives}
        VERBATIM)
endif()
add_custom_target(nexus_go_archive DEPENDS ${nexus_go_joined})
add_library(nexus_go STATIC IMPORTED GLOBAL)
set_target_properties(nexus_go PROPERTIES IMPORTED_LOCATION ${nexus_go_joined})
# What the helpers' packages ask the linker for (go list -deps -f '{{.CgoLDFLAGS}}' . in tools/nexusgo): runtime/cgo's
# threads (and dl, where the C library keeps it apart).
set_property(TARGET nexus_go PROPERTY INTERFACE_LINK_LIBRARIES Threads::Threads ${CMAKE_DL_LIBS})
