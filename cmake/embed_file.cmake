# A file's bytes as a C++ array, so the program carries it with no file to find at run time (the help sheet's banner:
# docs/nexus-banner.png, view.cpp helpBannerSource).
#
#   cmake -DIN=<file> -DOUT=<file.cpp> -DNAME=<symbol> -P embed_file.cmake
#
# Defines nexus::<NAME> (the bytes) and nexus::<NAME>Size.

file(READ "${IN}" hex HEX)
string(LENGTH "${hex}" digits)
math(EXPR size "${digits} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
file(WRITE "${OUT}.tmp" "// Generated from ${IN} by cmake/embed_file.cmake: do not edit.\n#include <cstddef>\n\n"
    "namespace nexus {\nextern const unsigned char ${NAME}[];\nextern const std::size_t ${NAME}Size;\n"
    "const unsigned char ${NAME}[] = {${bytes}};\nconst std::size_t ${NAME}Size = ${size};\n}\n")
file(RENAME "${OUT}.tmp" "${OUT}")
