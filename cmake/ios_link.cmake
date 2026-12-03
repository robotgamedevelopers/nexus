# The link's own libraries for iOS and iPadOS (included from cmake/ios.cmake), and for Android (cmake/android.cmake):
# what the desktop build takes from the machine (the system's ssh) these builds compile themselves, each pinned exactly, checked by its SHA-256 and compiled
# from its own sources unmodified. mosh's Instruction message is nexus's own code on every platform (cmake/mosh.cmake).
#
# - OpenSSL 3.5.10 (Apache-2.0, the 3.5 long-term-support line), libcrypto alone: the crypto under libssh2, and the
#   device's key (src/link/inapp_ssh.cpp). The SHA-256 is the one OpenSSL publishes beside the release
#   (openssl-3.5.10.tar.gz.sha256), whose signature (.asc) is by the OpenSSL release key named in the release's
#   doc/fingerprints.txt (B146 647E 45A7 B339 47AB 226B 2A2C 87D1 6169 2D40).
# - libssh2 (BSD-3-Clause) over OpenSSL, for the in-app ssh that runs `nexus-server new` (src/link/inapp_ssh.h): an iOS
#   app cannot run /usr/bin/ssh. Pinned to the upstream commit below, not a release: no libssh2 release has a
#   post-quantum key exchange (1.11.1, the last, has none), and the link offers nothing else
#   (docs/ios.md, "Post-quantum key exchange"). Upstream added mlkem768x25519-sha256 for its OpenSSL backend (>= 3.5)
#   in commit 3ba252e2a6fe; the pin is the tip of master after it, a GitHub-verified commit, whose archive is GitHub's
#   `git archive` of that tree. Move it to the first release that has it.
#
# Each builds with its own flags and -w: they are not ours to change, and nexus's warnings-as-errors cover nexus's code.

include(ExternalProject)
include(FetchContent)

# OpenSSL builds with its own Configure (Perl) and make: for an iOS device or the simulator at the app's oldest iOS, or
# for Android arm64 at the app's oldest API, with the NDK's clang (OpenSSL's NOTES-ANDROID.md: ANDROID_NDK_ROOT, and the
# NDK's tools first on PATH).
set(nexus_openssl_prefix ${CMAKE_BINARY_DIR}/_deps/nexus_openssl-install)
set(nexus_openssl_env)
if(NEXUS_ANDROID)
    set(nexus_openssl_target android-arm64)
    set(nexus_openssl_min -D__ANDROID_API__=${ANDROID_PLATFORM_LEVEL})
    cmake_path(GET CMAKE_C_COMPILER PARENT_PATH nexus_ndk_bin)
    set(nexus_openssl_env ${CMAKE_COMMAND} -E env "ANDROID_NDK_ROOT=${CMAKE_ANDROID_NDK}"
        "PATH=${nexus_ndk_bin}:$ENV{PATH}")
elseif(NEXUS_IOS_SIMULATOR)
    set(nexus_openssl_target iossimulator-arm64-xcrun)
    set(nexus_openssl_min -mios-simulator-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET})
else()
    set(nexus_openssl_target ios64-xcrun)
    set(nexus_openssl_min -mios-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET})
endif()
cmake_host_system_information(RESULT nexus_openssl_jobs QUERY NUMBER_OF_LOGICAL_CORES)
ExternalProject_Add(nexus_openssl
    URL https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz
    URL_HASH SHA256=809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    PREFIX ${CMAKE_BINARY_DIR}/_deps/nexus_openssl
    INSTALL_DIR ${nexus_openssl_prefix}
    BUILD_IN_SOURCE TRUE
    CONFIGURE_COMMAND ${nexus_openssl_env} perl ./Configure ${nexus_openssl_target} ${nexus_openssl_min} no-shared no-apps no-tests
        no-docs no-ui-console no-engine no-dso no-module no-legacy --prefix=<INSTALL_DIR> --libdir=lib
    BUILD_COMMAND ${nexus_openssl_env} make -j${nexus_openssl_jobs} build_libs
    INSTALL_COMMAND ${nexus_openssl_env} make install_dev
    BUILD_BYPRODUCTS ${nexus_openssl_prefix}/lib/libcrypto.a
    LOG_CONFIGURE TRUE LOG_BUILD TRUE LOG_INSTALL TRUE LOG_OUTPUT_ON_FAILURE TRUE)
file(MAKE_DIRECTORY ${nexus_openssl_prefix}/include)
add_library(nexus_libcrypto STATIC IMPORTED GLOBAL)
set_target_properties(nexus_libcrypto PROPERTIES IMPORTED_LOCATION ${nexus_openssl_prefix}/lib/libcrypto.a)
target_include_directories(nexus_libcrypto SYSTEM INTERFACE ${nexus_openssl_prefix}/include)
add_dependencies(nexus_libcrypto nexus_openssl)

# libssh2 is compiled from its sources here (its CMake looks for OpenSSL installed, not built beside it).
FetchContent_Declare(nexus_libssh2
    URL https://github.com/libssh2/libssh2/archive/2310526e5b594cf933ebffbe8e012129b87d137f.tar.gz
    URL_HASH SHA256=60daf2174560fedea1f3eb2e0f75d3272b4ad09ed4f5822b13c70769c572b595
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR no-cmake-here)
FetchContent_MakeAvailable(nexus_libssh2)

set(nexus_libssh2_src "${nexus_libssh2_SOURCE_DIR}/src")
add_library(nexus_libssh2 STATIC
    ${nexus_libssh2_src}/agent.c ${nexus_libssh2_src}/bcrypt_pbkdf.c ${nexus_libssh2_src}/blowfish.c
    ${nexus_libssh2_src}/channel.c ${nexus_libssh2_src}/comp.c ${nexus_libssh2_src}/chacha.c
    ${nexus_libssh2_src}/cipher-chachapoly.c ${nexus_libssh2_src}/crypt.c ${nexus_libssh2_src}/global.c
    ${nexus_libssh2_src}/hostkey.c ${nexus_libssh2_src}/keepalive.c ${nexus_libssh2_src}/kex.c
    ${nexus_libssh2_src}/knownhost.c ${nexus_libssh2_src}/mac.c ${nexus_libssh2_src}/misc.c
    ${nexus_libssh2_src}/openssl.c ${nexus_libssh2_src}/packet.c ${nexus_libssh2_src}/pem.c
    ${nexus_libssh2_src}/poly1305.c ${nexus_libssh2_src}/publickey.c ${nexus_libssh2_src}/scp.c
    ${nexus_libssh2_src}/session.c ${nexus_libssh2_src}/sftp.c ${nexus_libssh2_src}/transport.c
    ${nexus_libssh2_src}/userauth.c ${nexus_libssh2_src}/userauth_kbd_packet.c ${nexus_libssh2_src}/version.c)
# What libssh2's own configure finds on iOS and Android (its libssh2_config_cmake.h.in), stated rather than probed:
# the SDK and the NDK have each of these, but for memset_s, which bionic lacks (libssh2 then clears memory through a
# volatile function pointer, its own fallback).
target_compile_definitions(nexus_libssh2 PRIVATE LIBSSH2_OPENSSL HAVE_UNISTD_H HAVE_INTTYPES_H HAVE_SYS_SELECT_H
    HAVE_SYS_UIO_H HAVE_SYS_SOCKET_H HAVE_SYS_IOCTL_H HAVE_SYS_TIME_H HAVE_SYS_UN_H HAVE_ARPA_INET_H HAVE_NETINET_IN_H
    HAVE_GETTIMEOFDAY HAVE_STRTOLL HAVE_SNPRINTF HAVE_POLL HAVE_SELECT HAVE_O_NONBLOCK)
if(NOT NEXUS_ANDROID)
    target_compile_definitions(nexus_libssh2 PRIVATE HAVE_MEMSET_S)
endif()
target_include_directories(nexus_libssh2 SYSTEM PUBLIC "${nexus_libssh2_SOURCE_DIR}/include")
target_compile_options(nexus_libssh2 PRIVATE -w)
target_link_libraries(nexus_libssh2 PUBLIC nexus_libcrypto)
