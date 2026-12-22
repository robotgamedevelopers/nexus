# The release's scripts tree as C++ arrays, so the server carries a floor to start on when the tree on disk is refused
# and no last good bundle is kept (roadmap 3.4; app/engine/packaged_scripts.h). The modules are the ones
# StarlarkHost::load_game_tree reads: scripts/<area>/*.star for the six areas, no dotfiles, not recursive, named by their
# path from the repository root, in sorted order.
#
#   cmake -DROOT=<repository root> -DOUT=<file.cpp> -P embed_scripts.cmake
#
# Defines nexus::app::engine::packaged_scripts::kModules and kModuleCount.
cmake_minimum_required(VERSION 3.20)
foreach(v ROOT OUT)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "embed_scripts.cmake: ${v} is not set")
    endif()
endforeach()

set(files "")
foreach(area IN ITEMS prelude policy tools fleet sprint views)
    file(GLOB found LIST_DIRECTORIES false "${ROOT}/scripts/${area}/*.star")
    foreach(f IN LISTS found)
        get_filename_component(name "${f}" NAME)
        if(NOT name MATCHES "^\\.")
            list(APPEND files "${f}")
        endif()
    endforeach()
endforeach()
list(SORT files)
list(LENGTH files count)
if(count EQUAL 0)
    message(FATAL_ERROR "embed_scripts.cmake: no module under ${ROOT}/scripts: the floor would be empty")
endif()

set(arrays "")
set(table "")
set(i 0)
foreach(f IN LISTS files)
    file(RELATIVE_PATH rel "${ROOT}" "${f}")
    file(READ "${f}" hex HEX)
    string(LENGTH "${hex}" digits)
    math(EXPR size "${digits} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
    string(APPEND arrays "const unsigned char m${i}[] = {${bytes}0x00};\n")
    string(APPEND table "    {\"${rel}\", m${i}, ${size}},\n")
    math(EXPR i "${i} + 1")
endforeach()

file(WRITE "${OUT}.tmp"
    "// Generated from scripts/ by app/engine/cmake/embed_scripts.cmake: do not edit.\n"
    "#include \"app/engine/packaged_scripts.h\"\n\n"
    "namespace nexus::app::engine::packaged_scripts {\nnamespace {\n${arrays}}  // namespace\n\n"
    "const Module kModules[] = {\n${table}};\n"
    "const std::size_t kModuleCount = ${count};\n}  // namespace nexus::app::engine::packaged_scripts\n")
file(RENAME "${OUT}.tmp" "${OUT}")
