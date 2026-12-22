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
    cram_md5.h
    cram_md5.cpp
    mail.h
    mail_session.cpp
    mime.h
    mime.cpp
    transport.cpp
    vault_secrets.cpp
    no_tls_backend.cpp)
target_include_directories(nexus_app_outbound PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    ${CMAKE_CURRENT_SOURCE_DIR}/../../core
    ${CMAKE_CURRENT_SOURCE_DIR}/../vault/include)
target_link_libraries(nexus_app_outbound PUBLIC nexus_app_broker nexus_app_async_jobs nexus_app_vault)
target_compile_options(nexus_app_outbound PRIVATE ${outbound_warnings})

if(NEXUS_APP_TESTS OR NEXUS_OUTBOUND_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_OUTBOUND_MODELS)
    add_subdirectory(models)
endif()
