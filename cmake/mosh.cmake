# mosh's network layer (github.com/mobile-shell/mosh, GPL v3 or later with an OpenSSL exception), as the transport
# between nexus and nexus-server: its State Synchronization Protocol over UDP with AES-128-OCB, roaming, heartbeats,
# pacing, fragmentation and diff-based retransmission. Pinned to a release tag, compiled from its own sources unmodified.
# GPL v3 section 13 lets it be combined with nexus's AGPL v3; its notices stay in its files (see README.md, Licence).
#
# Only what Network::Transport needs is built: src/network, src/crypto with mosh's own OCB over the platform's AES (on
# macOS Apple's CommonCrypto, its `--with-crypto-library=apple-common-crypto`, no library to install; elsewhere OpenSSL's
# libcrypto, its `--with-crypto-library=openssl`), and src/util/timestamp.cc. mosh is built with autotools; its config.h
# is generated here from the same checks its configure.ac makes (cmake/mosh_config.h.in).
#
# The one protobuf message mosh sends, Instruction, is nexus's own code (src/link/instruction/transportinstruction.pb.h):
# protobuf's wire format by hand, byte for byte, under the header name mosh's sources include, so they still compile
# unmodified and nothing of protobuf or abseil is built, linked or loaded, on any platform.
#
# Needs zlib; and OpenSSL's libcrypto off macOS. On macOS zlib is in the SDK and the crypto is CommonCrypto: nothing to
# install. On Ubuntu: `apt install zlib1g-dev libssl-dev`.

include(CheckCXXSourceCompiles)
include(CheckIncludeFileCXX)
include(CheckSymbolExists)

FetchContent_Declare(mosh
    GIT_REPOSITORY https://github.com/mobile-shell/mosh.git
    GIT_TAG bc73a26316ede2a79259d859f8ee309b32412420   # mosh-1.4.0
    EXCLUDE_FROM_ALL)
# mosh has no CMakeLists.txt, so this only fetches it; its sources are compiled by the target below.
FetchContent_MakeAvailable(mosh)

find_package(ZLIB REQUIRED)

# config.h, from the checks mosh's configure.ac makes for the files built here.
check_include_file_cxx(sys/uio.h HAVE_SYS_UIO_H)
check_include_file_cxx(endian.h HAVE_ENDIAN_H)
check_include_file_cxx(sys/endian.h HAVE_SYS_ENDIAN_H)
check_include_file_cxx(strings.h HAVE_STRINGS_H)
if(APPLE)
    check_include_file_cxx(CommonCrypto/CommonCrypto.h HAVE_COMMONCRYPTO)
    if(NOT HAVE_COMMONCRYPTO)
        message(FATAL_ERROR "nexus: mosh's crypto is built over Apple's CommonCrypto here, and its header was not found.")
    endif()
    set(USE_APPLE_COMMON_CRYPTO_AES ON)
elseif(NEXUS_ANDROID)
    # Android's libcrypto is the one the build compiles (cmake/ios_link.cmake, included before this file).
    set(USE_OPENSSL_AES ON)
else()
    find_package(OpenSSL 3 COMPONENTS Crypto)
    if(NOT OpenSSL_FOUND)
        message(FATAL_ERROR "nexus: mosh's crypto is built over OpenSSL's libcrypto here, and it was not found. Install "
            "it (on Ubuntu: apt install libssl-dev), or configure with -DNEXUS_LINK=OFF.")
    endif()
    set(USE_OPENSSL_AES ON)
endif()
check_symbol_exists(IP_MTU_DISCOVER netinet/in.h HAVE_IP_MTU_DISCOVER)
check_symbol_exists(IP_RECVTOS netinet/in.h HAVE_IP_RECVTOS)
check_symbol_exists(clock_gettime time.h HAVE_CLOCK_GETTIME)
check_symbol_exists(mach_absolute_time mach/mach_time.h HAVE_MACH_ABSOLUTE_TIME)
check_symbol_exists(gettimeofday sys/time.h HAVE_GETTIMEOFDAY)
check_symbol_exists(posix_memalign stdlib.h HAVE_POSIX_MEMALIGN)
check_symbol_exists(OSSwapHostToBigInt64 libkern/OSByteOrder.h HAVE_OSX_SWAP)
check_symbol_exists(ffs strings.h HAVE_DECL_FFS)
set(endian_headers)
if(HAVE_ENDIAN_H)
    list(APPEND endian_headers endian.h)
elseif(HAVE_SYS_ENDIAN_H)
    list(APPEND endian_headers sys/types.h sys/endian.h)
else()
    list(APPEND endian_headers stdint.h)
endif()
check_symbol_exists(be64toh "${endian_headers}" HAVE_DECL_BE64TOH)
check_symbol_exists(betoh64 "${endian_headers}" HAVE_DECL_BETOH64)
check_symbol_exists(bswap64 "${endian_headers}" HAVE_DECL_BSWAP64)
check_cxx_source_compiles("int main() { return __builtin_ctz(2) == 1 ? 0 : 1; }" HAVE_DECL___BUILTIN_CTZ)
check_cxx_source_compiles("int main() { return __builtin_bswap64(1) != 0 ? 0 : 1; }" HAVE_DECL___BUILTIN_BSWAP64)
foreach(decl HAVE_DECL_FFS HAVE_DECL_BE64TOH HAVE_DECL_BETOH64 HAVE_DECL_BSWAP64 HAVE_DECL___BUILTIN_CTZ
        HAVE_DECL___BUILTIN_BSWAP64)
    if(${decl})
        set(${decl} 1)
    else()
        set(${decl} 0)
    endif()
endforeach()
set(mosh_config_dir "${CMAKE_CURRENT_BINARY_DIR}/mosh-config")
configure_file("${CMAKE_CURRENT_LIST_DIR}/mosh_config.h.in" "${mosh_config_dir}/config.h")

# The Instruction message mosh's sender and receiver exchange, nexus's own code with nexus's warnings as errors (set
# here: on iOS this file is read before CMakeLists.txt sets NEXUS_WARNINGS; mosh never builds on Windows).
add_library(nexus_mosh_instruction STATIC "${PROJECT_SOURCE_DIR}/src/link/instruction/transportinstruction.cpp")
target_include_directories(nexus_mosh_instruction PUBLIC "${PROJECT_SOURCE_DIR}/src/link/instruction")
target_compile_options(nexus_mosh_instruction PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wswitch-enum -Werror)

add_library(mosh_transport STATIC
    ${mosh_SOURCE_DIR}/src/network/network.cc
    ${mosh_SOURCE_DIR}/src/network/transportfragment.cc
    ${mosh_SOURCE_DIR}/src/network/compressor.cc
    ${mosh_SOURCE_DIR}/src/crypto/crypto.cc
    ${mosh_SOURCE_DIR}/src/crypto/base64.cc
    ${mosh_SOURCE_DIR}/src/crypto/ocb_internal.cc
    ${mosh_SOURCE_DIR}/src/util/timestamp.cc)
# SYSTEM: the transport's templates (networktransport-impl.h, transportsender-impl.h) are instantiated in nexus's own
# translation units, which compile with nexus's warnings as errors; mosh's headers are not ours to change.
target_include_directories(mosh_transport SYSTEM PUBLIC
    ${mosh_config_dir}
    ${mosh_SOURCE_DIR}/src/network
    ${mosh_SOURCE_DIR}/src/crypto
    ${mosh_SOURCE_DIR}/src/util)
# mosh's own sources build with no warning flags of nexus's (they are not ours to change); -w silences the warnings
# that clang raises on them by default (deprecated declarations among them), so the build log stays clean.
target_compile_options(mosh_transport PRIVATE -w)
target_link_libraries(mosh_transport PUBLIC nexus_mosh_instruction ZLIB::ZLIB)
if(USE_OPENSSL_AES AND NEXUS_ANDROID)
    target_link_libraries(mosh_transport PUBLIC nexus_libcrypto)
elseif(USE_OPENSSL_AES)
    target_link_libraries(mosh_transport PUBLIC OpenSSL::Crypto)
endif()
