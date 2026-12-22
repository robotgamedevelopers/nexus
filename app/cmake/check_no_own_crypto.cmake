# Fails when a source of the named app directories (not their tests) carries an implementation of SHA-2, Keccak/SHAKE,
# ML-DSA or Ed25519/X25519 of its own, found by constants every such implementation must hold: SHA-2's first round
# constant and first initial value, Keccak's third round constant, ML-DSA's modulus q, and for Curve25519 the Edwards
# d constant and the field prime 2^255-19 in the usual limb layouts (16-bit as TweetNaCl, 25.5-bit as ref10 and
# Monocypher, 51-bit as donna, whole hex) and the ladder's 121665/121666. Whitespace is ignored, so limb lists match
# however they are laid out. core/crypto is the one copy in nexus; app code calls it.
# Usage: cmake -DSOURCE_DIRS=<dir>[|<dir>...] -P check_no_own_crypto.cmake
if(NOT SOURCE_DIRS)
    message(FATAL_ERROR "check_no_own_crypto: SOURCE_DIRS is not set")
endif()
string(REPLACE "|" ";" dirs "${SOURCE_DIRS}")
set(sources "")
foreach(dir IN LISTS dirs)
    if(NOT IS_DIRECTORY "${dir}")
        message(FATAL_ERROR "check_no_own_crypto: not a directory: '${dir}'")
    endif()
    file(GLOB found_here "${dir}/*.cpp" "${dir}/*.h" "${dir}/*.c")
    if(NOT found_here)
        message(FATAL_ERROR "check_no_own_crypto: no sources under ${dir}")
    endif()
    list(APPEND sources ${found_here})
endforeach()
list(LENGTH sources count)
set(markers
    "0x428a2f98" "0x6a09e667" "0x800000000000808a" "8380417"
    # Ed25519 d, by limb layout: 16-bit, 25.5-bit, 51-bit, whole big-endian hex, little-endian bytes.
    "0x78a3,0x1359,0x4dca" "-10913610,13857413" "0x34dca135978a3" "52036cee2b6ffe73" "0xa3,0x78,0x59,0x13"
    # The field prime 2^255-19: its low limb at 51 and 26 bits.
    "0x7ffffffffffed" "0x3ffffed" "67108845"
    # The X25519 ladder's constant (a-2)/4 = 121665, or 121666, and TweetNaCl's 16-bit spelling of it.
    "121665" "121666" "0xdb41,1}")
set(found "")
foreach(src IN LISTS sources)
    file(READ "${src}" text)
    string(TOLOWER "${text}" text)
    string(REGEX REPLACE "[ \t\r\n]+" "" text "${text}")
    foreach(marker IN LISTS markers)
        string(FIND "${text}" "${marker}" at)
        if(NOT at EQUAL -1)
            list(APPEND found "${src} holds ${marker}")
        endif()
    endforeach()
endforeach()
if(found)
    string(REPLACE ";" "\n  " lines "${found}")
    message(FATAL_ERROR "check_no_own_crypto: crypto of its own; call core/crypto:\n  ${lines}")
endif()
message(STATUS "check_no_own_crypto: ${count} sources, no crypto of their own")
