# Does any step that installs a v2 build stage the source into it (drivers/source, with its NEXUS-SOURCE file)?
# cmake -DREPO=<checkout> -P package_source_check.cmake
# Prints "PACKAGE-SOURCE staged V1-NOT-MET" when none does; app/CMakeLists.txt passes the test on that line alone, so
# the step that stages it takes the mark off.
file(GLOB install_steps "${REPO}/core/supervisor/*.cpp" "${REPO}/core/cmake/*.cmake")
if(NOT EXISTS "${REPO}/core/cmake/install_cutover.cmake")
    message(FATAL_ERROR "the install step is not where this test looks: ${REPO}/core/cmake/install_cutover.cmake")
endif()
foreach(file IN LISTS install_steps)
    file(READ "${file}" text)
    if(text MATCHES "NEXUS-SOURCE")
        message(STATUS "the source is staged by ${file}")
        return()
    endif()
endforeach()
message(STATUS "PACKAGE-SOURCE staged V1-NOT-MET")
