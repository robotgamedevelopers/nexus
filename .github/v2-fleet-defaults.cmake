# Used only by the unified fleet configures, before their explicit -D arguments.
# Older app/tests forced six OFF cache entries with empty help text (#1762).
# Remove just that signature so option() supplies the defaults again. A normal
# configure writes documented options, so the next preload leaves them alone.
if(NOT "$ENV{RUNNER_ENVIRONMENT}" STREQUAL "self-hosted" OR
   NOT "${CMAKE_CACHEFILE_DIR}" STREQUAL "$ENV{NEXUS_BUILD}" OR
   NOT "${CMAKE_HOME_DIRECTORY}" STREQUAL "$ENV{GITHUB_WORKSPACE}")
    return()
endif()
get_filename_component(fleet_name "${CMAKE_CACHEFILE_DIR}" NAME)
get_filename_component(fleet_dir "${CMAKE_CACHEFILE_DIR}" DIRECTORY)
if(NOT "${fleet_dir}" STREQUAL "$ENV{RUNNER_WORKSPACE}/fleet-build" OR
   NOT fleet_name MATCHES "^v2-(unified-(linux-gcc|linux-clang|macos-arm64)|models|nightly-tier)$")
    return()
endif()

set(old_options APP_STORE_TESTS APP_STORE_MODELS NEXUS_VAULT_TESTS NEXUS_VAULT_MODELS
                NEXUS_APP_BUS_TESTS NEXUS_APP_BUS_MODELS)
foreach(key IN LISTS old_options)
    get_property(help CACHE "${key}" PROPERTY HELPSTRING)
    get_property(type CACHE "${key}" PROPERTY TYPE)
    get_property(value CACHE "${key}" PROPERTY VALUE)
    if(NOT "${type}" STREQUAL "BOOL" OR NOT "${value}" STREQUAL "OFF" OR
       NOT "${help}" STREQUAL "")
        return()
    endif()
endforeach()
message(STATUS "Restoring store, vault and bus option defaults in ${fleet_name}")
foreach(key IN LISTS old_options)
    unset(${key} CACHE)
endforeach()
