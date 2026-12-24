# The pinned OpenSSL of outbound calls (roadmap row 1.11, decided): openssl-3.5.10, the release the mobile clients pin
# (the same archive and SHA-256 as cmake/ios_link.cmake, which v2 does not include), linked statically. Used where
# the system has no OpenSSL 3.5 or later: macOS (its system library is LibreSSL) and Linux older than 3.5. Not on
# Windows, where the engine is not built: there the caller links no backend.
#
# Where it comes from, in this order:
#   1. NEXUS_OPENSSL_ROOT (a CMake variable, or the environment's): an install of exactly this pin that a runner keeps
#      in its machine cache, made once by .github/openssl-pinned.sh. It must hold the stamp that script writes
#      (nexus-openssl.stamp: the archive's name and SHA-256, the Configure target, the options and the oldest macOS); any other directory
#      is refused by name, never used.
#   2. Elsewhere on macOS and Linux, when perl and make are found: built here once per build directory
#      (ExternalProject, the archive checked against its SHA-256), the same Configure options as the script.
#   3. Otherwise none: the caller links no backend and every outbound call fails by name (no_tls_backend.cpp).
#
# nexus_openssl_pinned(<result-var> <why-var>) sets <result-var> to ON and defines the imported targets
# nexus_pinned_ssl and nexus_pinned_crypto (static, with their system libraries), or sets it OFF and <why-var> to why.

set(NEXUS_OPENSSL_PIN_VERSION 3.5.10)
set(NEXUS_OPENSSL_PIN_URL https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz)
set(NEXUS_OPENSSL_PIN_SHA256 809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03)
# The Configure options every build of the pin uses (the script reads this line: keep it one line). no-autoload-config
# and an openssldir only root can write: the library in the app reads no configuration or root file of the machine that
# built it, a path another login of the user's machine could otherwise make.
set(NEXUS_OPENSSL_PIN_OPTIONS no-shared no-apps no-tests no-docs no-ui-console no-engine no-dso no-module no-legacy no-autoload-config --openssldir=/var/empty/nexus-openssl)

set(NEXUS_OPENSSL_ROOT "$ENV{NEXUS_OPENSSL_ROOT}" CACHE PATH
    "An install of the pinned openssl-3.5.10 made by .github/openssl-pinned.sh (empty: build it here)")

# The Configure target for this platform, or empty when there is none.
function(nexus_openssl_pin_target out)
    set(t "")
    list(LENGTH CMAKE_OSX_ARCHITECTURES architectures)
    if(architectures GREATER 1)
        # One Configure target is one architecture: a universal build has none.
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        if(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64" OR (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64"))
            set(t darwin64-x86_64-cc)
        else()
            set(t darwin64-arm64-cc)
        endif()
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
            set(t linux-aarch64)
        elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
            set(t linux-x86_64)
        endif()
    endif()
    set(${out} "${t}" PARENT_SCOPE)
endfunction()

function(nexus_openssl_pinned_imported prefix deps)
    set(ssl_lib ${prefix}/lib/libssl.a)
    set(crypto_lib ${prefix}/lib/libcrypto.a)
    set(system_libs)
    if(NOT APPLE)
        set(system_libs pthread ${CMAKE_DL_LIBS})
    endif()
    file(MAKE_DIRECTORY ${prefix}/include)
    add_library(nexus_pinned_crypto STATIC IMPORTED GLOBAL)
    set_target_properties(nexus_pinned_crypto PROPERTIES IMPORTED_LOCATION ${crypto_lib})
    target_include_directories(nexus_pinned_crypto SYSTEM INTERFACE ${prefix}/include)
    target_link_libraries(nexus_pinned_crypto INTERFACE ${system_libs})
    add_library(nexus_pinned_ssl STATIC IMPORTED GLOBAL)
    set_target_properties(nexus_pinned_ssl PROPERTIES IMPORTED_LOCATION ${ssl_lib})
    target_include_directories(nexus_pinned_ssl SYSTEM INTERFACE ${prefix}/include)
    target_link_libraries(nexus_pinned_ssl INTERFACE nexus_pinned_crypto)
    if(deps)
        add_dependencies(nexus_pinned_crypto ${deps})
        add_dependencies(nexus_pinned_ssl ${deps})
    endif()
endfunction()

function(nexus_openssl_pinned result why)
    set(${result} OFF PARENT_SCOPE)
    nexus_openssl_pin_target(target)
    list(LENGTH CMAKE_OSX_ARCHITECTURES architectures)
    if(architectures GREATER 1)
        set(${why} "a universal build (${CMAKE_OSX_ARCHITECTURES}) has no pinned OpenSSL: its Configure targets are one architecture each"
            PARENT_SCOPE)
        return()
    endif()
    if(target STREQUAL "")
        set(${why} "no Configure target of the pinned OpenSSL for ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}"
            PARENT_SCOPE)
        return()
    endif()
    string(REPLACE ";" " " options "${NEXUS_OPENSSL_PIN_OPTIONS}")
    set(stamp "openssl-${NEXUS_OPENSSL_PIN_VERSION}.tar.gz ${NEXUS_OPENSSL_PIN_SHA256} ${target} ${options}")
    if(APPLE)
        string(APPEND stamp " macos=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()

    # 1. The runner's own install of the pin.
    if(NOT NEXUS_OPENSSL_ROOT STREQUAL "")
        set(have "")
        if(EXISTS ${NEXUS_OPENSSL_ROOT}/nexus-openssl.stamp)
            file(STRINGS ${NEXUS_OPENSSL_ROOT}/nexus-openssl.stamp have LIMIT_COUNT 1)
        endif()
        if(NOT have STREQUAL stamp)
            message(FATAL_ERROR "outbound: NEXUS_OPENSSL_ROOT ${NEXUS_OPENSSL_ROOT} is not an install of the pin "
                                "(its nexus-openssl.stamp says '${have}', not '${stamp}'): remake it with "
                                ".github/openssl-pinned.sh, or unset NEXUS_OPENSSL_ROOT")
        endif()
        nexus_openssl_pinned_imported(${NEXUS_OPENSSL_ROOT} "")
        set(${result} ON PARENT_SCOPE)
        set(${why} "the runner's install of the pin, ${NEXUS_OPENSSL_ROOT}" PARENT_SCOPE)
        return()
    endif()

    # 2. Built here, once per build directory.
    find_program(nexus_openssl_perl perl)
    find_program(nexus_openssl_make NAMES gmake make)
    if(NOT nexus_openssl_perl OR NOT nexus_openssl_make)
        set(${why} "no perl or make to build the pinned OpenSSL, and no NEXUS_OPENSSL_ROOT" PARENT_SCOPE)
        return()
    endif()
    include(ExternalProject)
    set(prefix ${CMAKE_BINARY_DIR}/_deps/nexus_outbound_openssl-install)
    set(extra)
    if(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
        set(extra -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET})
    endif()
    cmake_host_system_information(RESULT jobs QUERY NUMBER_OF_LOGICAL_CORES)
    if(DEFINED ENV{CMAKE_BUILD_PARALLEL_LEVEL})
        set(jobs $ENV{CMAKE_BUILD_PARALLEL_LEVEL})
    endif()
    ExternalProject_Add(nexus_outbound_openssl
        URL ${NEXUS_OPENSSL_PIN_URL}
        URL_HASH SHA256=${NEXUS_OPENSSL_PIN_SHA256}
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        PREFIX ${CMAKE_BINARY_DIR}/_deps/nexus_outbound_openssl
        INSTALL_DIR ${prefix}
        BUILD_IN_SOURCE TRUE
        CONFIGURE_COMMAND ${nexus_openssl_perl} ./Configure ${target} ${extra} ${NEXUS_OPENSSL_PIN_OPTIONS}
            --prefix=<INSTALL_DIR> --libdir=lib
        BUILD_COMMAND ${nexus_openssl_make} -j${jobs} build_libs
        INSTALL_COMMAND ${nexus_openssl_make} install_dev
        BUILD_BYPRODUCTS ${prefix}/lib/libssl.a ${prefix}/lib/libcrypto.a
        LOG_CONFIGURE TRUE LOG_BUILD TRUE LOG_INSTALL TRUE LOG_OUTPUT_ON_FAILURE TRUE)
    nexus_openssl_pinned_imported(${prefix} nexus_outbound_openssl)
    set(${result} ON PARENT_SCOPE)
    set(${why} "built here from the pin (${target})" PARENT_SCOPE)
endfunction()
