#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NexusViewsBundle NexusViewsBundle;
typedef struct NexusViewsRespBuf NexusViewsRespBuf;

typedef struct NexusViewsModuleInput {
    const char* name;
    const char* source;
    size_t source_len;
} NexusViewsModuleInput;

typedef struct NexusViewsEvalLimits {
    uint64_t max_steps;
    uint64_t max_ticks;
    uint64_t max_duration_ms;
    size_t max_heap_bytes;
    size_t max_callstack_depth;
} NexusViewsEvalLimits;

typedef struct NexusViewsEvalStats {
    uint64_t steps;
    uint64_t duration_us;
} NexusViewsEvalStats;

typedef void (*NexusViewsHostInvokeFn)(
    void* host_ctx,
    const char* cap_ptr,
    size_t cap_len,
    const char* args_json_ptr,
    size_t args_json_len,
    NexusViewsRespBuf* resp);

typedef void (*NexusViewsTestResetFn)(void* host_ctx);

typedef struct NexusViewsHostCallbacks {
    void* host_ctx;
    NexusViewsHostInvokeFn host_invoke;
    NexusViewsTestResetFn test_reset;
} NexusViewsHostCallbacks;

typedef struct NexusViewsOwnedStr {
    char* ptr;
    size_t len;
} NexusViewsOwnedStr;

typedef struct NexusViewsCompileResult {
    NexusViewsBundle* bundle;
    size_t test_count;
    NexusViewsOwnedStr error;
} NexusViewsCompileResult;

typedef struct NexusViewsCallResult {
    int32_t ok;
    NexusViewsOwnedStr result_json;
    NexusViewsOwnedStr error;
    NexusViewsEvalStats stats;
} NexusViewsCallResult;

void nexus_views_resp_set(NexusViewsRespBuf* resp, const char* ptr, size_t len, int32_t ok);
void nexus_views_string_free(char* ptr);
void nexus_views_bundle_free(NexusViewsBundle* bundle);
size_t nexus_views_bundle_module_count(const NexusViewsBundle* bundle);
size_t nexus_views_bundle_test_count(const NexusViewsBundle* bundle);
uint64_t nexus_views_bundle_compile_steps(const NexusViewsBundle* bundle);

NexusViewsCompileResult nexus_views_compile_bundle(
    const NexusViewsModuleInput* modules,
    size_t module_count,
    NexusViewsEvalLimits limits,
    NexusViewsHostCallbacks callbacks);

NexusViewsCallResult nexus_views_bundle_call(
    const NexusViewsBundle* bundle,
    const char* module_name,
    const char* fn_name,
    const char* args_json,
    NexusViewsEvalLimits limits,
    NexusViewsHostCallbacks callbacks);

#ifdef __cplusplus
}
#endif
