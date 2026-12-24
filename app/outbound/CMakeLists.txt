# nexus application: the outbound HTTPS client nexus_mail, nexus_bsky and nexus_discord share (roadmap row 1.11).
# Built with the unified engine (app/CMakeLists.txt), beside the vault it leases credentials from.
if(MSVC)
    set(outbound_warnings /W4 /WX /permissive- /utf-8)
else()
    set(outbound_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

option(NEXUS_OUTBOUND_MODELS "Register the OutboundCall TLA+ model, its witnesses and its trace walk (needs java and TLA2TOOLS_JAR)" OFF)

add_library(nexus_app_outbound STATIC
    outbound.h
    connection.h
    connection.cpp
    https_client.cpp
    bsky.h
    bsky.cpp
    cram_md5.h
    cram_md5.cpp
    discord.h
    discord.cpp
    mail.h
    mail_session.cpp
    mime.h
    mime.cpp
    text.h
    transport.cpp
    vault_secrets.cpp
    no_tls_backend.cpp)
target_include_directories(nexus_app_outbound PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    ${CMAKE_CURRENT_SOURCE_DIR}/../../core
    ${CMAKE_CURRENT_SOURCE_DIR}/../vault/include)
target_link_libraries(nexus_app_outbound PUBLIC nexus_app_broker nexus_app_async_jobs nexus_app_vault)
target_compile_options(nexus_app_outbound PRIVATE ${outbound_warnings})

# The TLS library (row 1.11, decided): OpenSSL 3.5 LTS. The system's libssl where it is 3.5 or later (every Linux
# nexus-pr runner, Ubuntu 26.04: 3.5.5). Elsewhere the pinned openssl-3.5.10 the mobile clients build is to be built and
# cached per runner, as Prax is; until that cache exists such a build links none and every outbound call fails by name
# (no_tls_backend.cpp), never silently.
option(NEXUS_OUTBOUND_OPENSSL "Link OpenSSL 3.5 or later for outbound calls when it is found" ON)
if(NEXUS_OUTBOUND_OPENSSL AND NOT APPLE AND NOT WIN32)
    find_package(OpenSSL 3.5 QUIET)
endif()
if(OPENSSL_FOUND AND OPENSSL_VERSION VERSION_GREATER_EQUAL 3.5)
    target_sources(nexus_app_outbound PRIVATE openssl_backend.cpp)
    target_compile_definitions(nexus_app_outbound PUBLIC NEXUS_OUTBOUND_OPENSSL=1)
    target_link_libraries(nexus_app_outbound PUBLIC OpenSSL::SSL OpenSSL::Crypto)
    set(NEXUS_OUTBOUND_HAS_OPENSSL ON)
    message(STATUS "outbound: OpenSSL ${OPENSSL_VERSION} (hybrid post-quantum TLS 1.3)")
else()
    set(NEXUS_OUTBOUND_HAS_OPENSSL OFF)
    message(STATUS "outbound: no OpenSSL 3.5 or later; outbound calls fail by name (no_tls_backend.cpp)")
endif()
set(NEXUS_OUTBOUND_HAS_OPENSSL ${NEXUS_OUTBOUND_HAS_OPENSSL} PARENT_SCOPE)  # what the application module loads

if(NEXUS_APP_TESTS OR NEXUS_OUTBOUND_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_OUTBOUND_MODELS)
    add_subdirectory(models)
endif()
