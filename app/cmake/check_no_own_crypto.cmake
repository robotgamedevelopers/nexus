# Fails when a source under the named directories carries an implementation of a hash, cipher or signature of its
# own, found by constants every such implementation must hold. core/crypto is the one copy in nexus; app code calls it.
#
# Usage: cmake -DSOURCE_DIRS=<dir>[|<dir>...] [-DALLOW=<path part>[|...]] -P check_no_own_crypto.cmake
#   Every .c .cc .cpp .h .hpp .inc .mm and .rs file under each directory is read, recursively. A file whose path holds
#   one of the ALLOW parts may hold markers (the files still to move to core/crypto, each with its row); an ALLOW part
#   that names no file, or whose files hold no marker, is stale and fails the guard, so the list only shrinks.
#
# Matching ignores case, whitespace and digit separators (' and _), so limb lists and tables match however laid out.
# Hex markers match anywhere; decimal markers only as a whole number. Markers, by algorithm:
#   SHA-2     first round constant, first initial value (also as big-endian bytes)
#   SHA-1     its fifth initial value and first round constant
#   MD5       its first round constant (its initial values are four of SHA-1's)
#   Keccak    third round constant
#   ML-DSA    q = 8380417
#   ML-KEM    q = 3329, q^-1 mod 2^16 = 62209, and the first NTT zetas
#   AES       the S-box's first bytes and the first T-table word
#   ChaCha20  "expand 32-byte k", and its first word
#   Ed25519   d in 16-bit, 25.5-bit and 51-bit limbs, whole hex and little-endian bytes
#   X25519    the field prime's low limb (51 and 26 bits), the ladder constant 121665 or 121666, TweetNaCl's spelling
if(NOT SOURCE_DIRS)
    message(FATAL_ERROR "check_no_own_crypto: SOURCE_DIRS is not set")
endif()
string(REPLACE "|" ";" dirs "${SOURCE_DIRS}")
set(allow "")
if(ALLOW)
    string(REPLACE "|" ";" allow "${ALLOW}")
endif()
set(sources "")
foreach(dir IN LISTS dirs)
    if(NOT IS_DIRECTORY "${dir}")
        message(FATAL_ERROR "check_no_own_crypto: not a directory: '${dir}'")
    endif()
    file(GLOB_RECURSE found_here "${dir}/*.c" "${dir}/*.cc" "${dir}/*.cpp" "${dir}/*.h" "${dir}/*.hpp" "${dir}/*.inc"
         "${dir}/*.mm" "${dir}/*.rs")
    if(NOT found_here)
        message(FATAL_ERROR "check_no_own_crypto: no sources under ${dir}")
    endif()
    list(APPEND sources ${found_here})
endforeach()
set(hex_markers
    "0x428a2f98" "0x6a09e667" "0x6a,0x09,0xe6,0x67"
    "0xc3d2e1f0" "0x5a827999"
    "0xd76aa478"
    "0x800000000000808a"
    "2285,2571,2970,1812"
    "0x63,0x7c,0x77,0x7b" "0xc66363a5"
    "expand32-bytek" "0x61707865"
    "0x78a3,0x1359,0x4dca" "-10913610,13857413" "0x34dca135978a3" "52036cee2b6ffe73" "0xa3,0x78,0x59,0x13"
    "0x7ffffffffffed" "0x3ffffed" "0xdb41,1}")
set(decimal_markers "8380417" "3329" "62209" "121665" "121666" "67108845")
set(found "")
set(skipped 0)
set(count 0)
foreach(part IN LISTS allow)
    string(MD5 key "${part}")
    set(allow_files_${key} 0)
    set(allow_hits_${key} 0)
endforeach()
foreach(src IN LISTS sources)
    file(READ "${src}" raw)
    string(TOLOWER "${raw}" raw)
    # For tables and hex: whitespace and separators dropped. For whole decimals: separators between digits dropped,
    # whitespace kept, so "q 8380417" still has its boundary.
    string(REGEX REPLACE "[ \t\r\n'_]+" "" text "${raw}")
    string(REGEX REPLACE "([0-9])['_]([0-9])" "\\1\\2" spaced "${raw}")
    set(hits "")
    foreach(marker IN LISTS hex_markers)
        string(FIND "${text}" "${marker}" at)
        if(NOT at EQUAL -1)
            list(APPEND hits "${marker}")
        endif()
    endforeach()
    foreach(marker IN LISTS decimal_markers)
        if(spaced MATCHES "(^|[^0-9a-z])${marker}([^0-9a-z]|$)")
            list(APPEND hits "${marker}")
        endif()
    endforeach()
    set(allowed FALSE)
    foreach(part IN LISTS allow)
        string(FIND "${src}" "${part}" at)
        if(NOT at EQUAL -1)
            set(allowed TRUE)
            string(MD5 key "${part}")
            math(EXPR allow_files_${key} "${allow_files_${key}} + 1")
            if(hits)
                math(EXPR allow_hits_${key} "${allow_hits_${key}} + 1")
            endif()
        endif()
    endforeach()
    if(allowed)
        math(EXPR skipped "${skipped} + 1")
        continue()
    endif()
    math(EXPR count "${count} + 1")
    foreach(marker IN LISTS hits)
        list(APPEND found "${src} holds ${marker}")
    endforeach()
endforeach()
foreach(part IN LISTS allow)
    string(MD5 key "${part}")
    if(allow_files_${key} EQUAL 0)
        list(APPEND found "allowed '${part}' names no source: a stale entry, remove it")
    elseif(allow_hits_${key} EQUAL 0)
        list(APPEND found "allowed '${part}' holds no marker any more: a stale entry, remove it")
    endif()
endforeach()
if(found)
    string(REPLACE ";" "\n  " lines "${found}")
    message(FATAL_ERROR "check_no_own_crypto: crypto of its own; call core/crypto:\n  ${lines}")
endif()
message(STATUS "check_no_own_crypto: ${count} sources, no crypto of their own (${skipped} allowed)")
