# A stand-in for a walk on real files that is cut short: it places a build the way the store does, sealed (mode
# 555), beside the trace it was to write, and fails before cleaning up, as a walk killed at its time limit does.
# Run by tlc_unsealed.cmake through tlc.cmake as `cmake -P sealing_walk.cmake <trace path>`.

cmake_minimum_required(VERSION 3.28)

if(NOT DEFINED CMAKE_ARGV3 OR "${CMAKE_ARGV3}" STREQUAL "")
    message(FATAL_ERROR "sealing_walk.cmake: no trace path")
endif()
get_filename_component(dir "${CMAKE_ARGV3}" DIRECTORY)
set(build "${dir}/walk-files/server/builds/0123")
file(MAKE_DIRECTORY "${build}/bin")
file(WRITE "${build}/bin/nexus-server" "placed\n")
file(CHMOD "${build}/bin/nexus-server" PERMISSIONS OWNER_READ OWNER_EXECUTE GROUP_READ GROUP_EXECUTE)
file(CHMOD "${build}/bin" "${build}" DIRECTORY_PERMISSIONS
     OWNER_READ OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
message(FATAL_ERROR "sealing_walk: cut short with ${build} sealed")
