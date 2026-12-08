// nexus application, layer A1: C ABI entry boundary for application.dylib / .so / .dll (docs/design/nexus-2.md,
// "Process model" and "Swapping the application layer"; docs/design/nexus-2-layers.md, §A1).
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  if defined(NEXUS_APP_MODULE_EXPORTS)
#    define NEXUS_APP_EXPORT __declspec(dllexport)
#  else
#    define NEXUS_APP_EXPORT
#  endif
#else
#  if defined(__GNUC__) || defined(__clang__)
#    define NEXUS_APP_EXPORT __attribute__((visibility("default")))
#  else
#    define NEXUS_APP_EXPORT
#  endif
#endif

#define NEXUS_APP_ABI_VERSION 1u

#define NEXUS_APP_FLAG_EXPECT_HANDOVER (1u << 0)

#define NEXUS_APP_SYM_MANIFEST   "nexus_app_manifest"
#define NEXUS_APP_SYM_RUN_SERVER "nexus_app_run_server"
#define NEXUS_APP_SYM_RUN_WINDOW "nexus_app_run_window"

typedef struct NexusAppManifest {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t core_major;
    uint32_t core_min_minor;
    uint32_t core_minor;
    uint64_t schema_build;
    const char* app_version;
    const uint32_t* record_versions_read;
    size_t record_versions_read_count;
    const uint32_t* record_versions_written;
    size_t record_versions_written_count;
    uint32_t record_write;
} NexusAppManifest;

typedef struct NexusAppRunOptions {
    uint32_t struct_size;
    uint32_t abi_version;
    intptr_t connection_handle;
    uint32_t flags;
    uint32_t expected_held;
    uint64_t heartbeat_timeout_ms;
    char error_buf[512];
} NexusAppRunOptions;

typedef const NexusAppManifest* (*NexusAppManifestFn)(void);
typedef int (*NexusAppRunFn)(NexusAppRunOptions* options);

NEXUS_APP_EXPORT const NexusAppManifest* nexus_app_manifest(void);
NEXUS_APP_EXPORT int nexus_app_run_server(NexusAppRunOptions* options);
NEXUS_APP_EXPORT int nexus_app_run_window(NexusAppRunOptions* options);

#ifdef __cplusplus
}
#endif
