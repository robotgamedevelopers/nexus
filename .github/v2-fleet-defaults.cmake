# Used only by the unified fleet configures, before their explicit -D arguments.
# A configure after #1762 can restore option help text but leave the three
# test switches OFF. The fleet never requests all three OFF. On first use,
# let option() restore their defaults together. Model options already default
# OFF and a model run can have turned them back ON, so leave them alone.
if(NOT "$ENV{RUNNER_ENVIRONMENT}" STREQUAL "self-hosted" OR
   NOT "${CMAKE_BINARY_DIR}" STREQUAL "$ENV{NEXUS_BUILD}" OR
   NOT "${CMAKE_SOURCE_DIR}" STREQUAL "$ENV{GITHUB_WORKSPACE}")
    return()
endif()
get_filename_component(fleet_name "${CMAKE_BINARY_DIR}" NAME)
get_filename_component(fleet_dir "${CMAKE_BINARY_DIR}" DIRECTORY)
if(NOT "${fleet_dir}" STREQUAL "$ENV{RUNNER_WORKSPACE}/fleet-build" OR
   NOT fleet_name MATCHES "^v2-(unified-(linux-gcc|linux-clang|macos-arm64)|models|nightly-tier)$")
    return()
endif()

# Mark clean and fresh caches too. A later deliberate all-OFF selection
# must survive even if this first configure had no entries to repair.
if(DEFINED CACHE{NEXUS_FLEET_TEST_DEFAULTS_1762})
    return()
endif()
set(NEXUS_FLEET_TEST_DEFAULTS_1762 1 CACHE INTERNAL "Checked unified fleet test defaults after #1762")

set(old_options APP_STORE_TESTS NEXUS_VAULT_TESTS NEXUS_APP_BUS_TESTS)
foreach(key IN LISTS old_options)
    get_property(type CACHE "${key}" PROPERTY TYPE)
    get_property(value CACHE "${key}" PROPERTY VALUE)
    if(NOT "${type}" STREQUAL "BOOL" OR NOT "${value}" STREQUAL "OFF")
        return()
    endif()
endforeach()
message(STATUS "Restoring store, vault and bus test defaults in ${fleet_name}")
foreach(key IN LISTS old_options)
    unset(${key} CACHE)
endforeach()
