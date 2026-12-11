// nexus core/application C ABI run options shared between core and app (docs/design/nexus-2-layers.md, §A1).
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NexusAppRunOptions {
    uint32_t struct_size;
    uint32_t abi_version;
    intptr_t connection_handle;
    uint32_t flags;
    uint32_t expected_held;
    uint64_t heartbeat_timeout_ms;
    char error_buf[512];
} NexusAppRunOptions;

typedef int (*NexusAppRunFn)(NexusAppRunOptions* options);

#ifdef __cplusplus
}
#endif
