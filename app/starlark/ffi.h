#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NexusA13Bundle NexusA13Bundle;
typedef struct NexusA13RespBuf NexusA13RespBuf;

typedef struct NexusA13ModuleInput {
    const char* name;
    const char* source;
    size_t source_len;
} NexusA13ModuleInput;

typedef struct NexusA13EvalLimits {
    uint64_t max_steps;
    uint64_t max_ticks;
    uint64_t max_duration_ms;
    size_t max_heap_bytes;
    size_t max_callstack_depth;
} NexusA13EvalLimits;

typedef struct NexusA13EvalStats {
    uint64_t steps;
    uint64_t duration_us;
} NexusA13EvalStats;

typedef void (*NexusA13HostInvokeFn)(
    void* host_ctx,
    const char* cap_ptr,
    size_t cap_len,
    const char* args_json_ptr,
    size_t args_json_len,
    NexusA13RespBuf* resp);

typedef void (*NexusA13TestResetFn)(void* host_ctx);

typedef void (*NexusA13BytesSinkFn)(
    void* sink_ctx,
    const uint8_t* ptr,
    size_t len);

// The evaluating thread's CPU time and the wall clock, in microseconds from any fixed start. A null read is the machine's.
typedef struct NexusA13EvalClock {
    void* clock_ctx;
    void (*read)(void* clock_ctx, uint64_t* cpu_us, uint64_t* wall_us);
} NexusA13EvalClock;

typedef struct NexusA13HostCallbacks {
    void* host_ctx;
    NexusA13HostInvokeFn host_invoke;
    NexusA13TestResetFn test_reset;
    NexusA13EvalClock clock;
} NexusA13HostCallbacks;

typedef struct NexusA13OwnedStr {
    char* ptr;
    size_t len;
} NexusA13OwnedStr;

typedef struct NexusA13CompileResult {
    NexusA13Bundle* bundle;
    size_t test_count;
    NexusA13OwnedStr schemas_json;
    NexusA13OwnedStr pins_json;
    NexusA13OwnedStr error;
} NexusA13CompileResult;

typedef struct NexusA13CallResult {
    int32_t ok;
    NexusA13OwnedStr result_json;
    NexusA13OwnedStr error;
    NexusA13EvalStats stats;
} NexusA13CallResult;

typedef struct NexusA13UiEvalResult {
    int32_t ok;
    NexusA13OwnedStr error;
    NexusA13OwnedStr err_module;
    uint32_t err_line;
    uint32_t err_col;
    NexusA13EvalStats stats;
} NexusA13UiEvalResult;

void nexus_a13_resp_set(NexusA13RespBuf* resp, const char* ptr, size_t len, int32_t ok);
void nexus_a13_string_free(char* ptr);
void nexus_a13_bundle_free(NexusA13Bundle* bundle);
size_t nexus_a13_bundle_module_count(const NexusA13Bundle* bundle);
size_t nexus_a13_bundle_test_count(const NexusA13Bundle* bundle);
NexusA13OwnedStr nexus_a13_bundle_schemas_json(const NexusA13Bundle* bundle);
NexusA13OwnedStr nexus_a13_bundle_pins_json(const NexusA13Bundle* bundle);

NexusA13CompileResult nexus_a13_compile_bundle(
    const NexusA13ModuleInput* modules,
    size_t module_count,
    NexusA13EvalLimits limits,
    NexusA13HostCallbacks callbacks,
    const char* prev_schemas_json,
    const char* prev_pins_json);

NexusA13CallResult nexus_a13_bundle_call(
    const NexusA13Bundle* bundle,
    const char* module_name,
    const char* fn_name,
    const char* args_json,
    NexusA13EvalLimits limits,
    NexusA13HostCallbacks callbacks);

typedef void (*NexusA13SliceResultFn)(
    void* out_ctx,
    int32_t ok,
    const char* ptr,
    size_t len,
    NexusA13EvalStats stats);

void nexus_a13_bundle_call_slice(
    const NexusA13Bundle* bundle,
    const char* module_ptr,
    size_t module_len,
    const char* fn_ptr,
    size_t fn_len,
    const char* args_json_ptr,
    size_t args_json_len,
    NexusA13EvalLimits limits,
    NexusA13HostCallbacks callbacks,
    void* out_ctx,
    NexusA13SliceResultFn out_cb);

void nexus_a13_bundle_call_exported_slice(
    const NexusA13Bundle* bundle,
    const char* module_ptr,
    size_t module_len,
    const char* fn_ptr,
    size_t fn_len,
    const char* args_json_ptr,
    size_t args_json_len,
    NexusA13EvalLimits limits,
    NexusA13HostCallbacks callbacks,
    void* out_ctx,
    NexusA13SliceResultFn out_cb);

size_t nexus_a13_bundle_frozen_heap_bytes(const NexusA13Bundle* bundle);

NexusA13UiEvalResult nexus_a13_bundle_eval_ui(
    const NexusA13Bundle* bundle,
    const char* module_name,
    const char* fn_name,
    const char* ctx_json,
    NexusA13EvalLimits limits,
    NexusA13HostCallbacks callbacks,
    NexusA13BytesSinkFn bytes_sink,
    void* sink_ctx);

#ifdef __cplusplus
}
#endif
