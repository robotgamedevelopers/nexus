#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

extern "C" {

struct NexusFleetBundle;
using NexusFleetSliceCb = void (*)(void* ctx, int32_t ok, const char* ptr, size_t len);

NexusFleetBundle* nexus_fleet_bundle_load(
    const char* dir_ptr,
    size_t dir_len,
    void* err_ctx,
    NexusFleetSliceCb err_cb);

void nexus_fleet_bundle_free(NexusFleetBundle* bundle);
size_t nexus_fleet_bundle_frozen_heap_bytes(const NexusFleetBundle* bundle);
void nexus_fleet_reset_host(const NexusFleetBundle* bundle);
uint64_t nexus_fleet_host_rev(const NexusFleetBundle* bundle);

void nexus_fleet_call_slice(
    const NexusFleetBundle* bundle,
    const char* mod_ptr,
    size_t mod_len,
    const char* fn_ptr,
    size_t fn_len,
    const char* args_ptr,
    size_t args_len,
    uint64_t max_ticks,
    size_t max_heap_bytes,
    size_t max_callstack_depth,
    void* out_ctx,
    NexusFleetSliceCb out_cb);

void nexus_fleet_eval_adhoc(
    const char* script_ptr,
    size_t script_len,
    uint64_t max_ticks,
    size_t max_heap_bytes,
    size_t max_callstack_depth,
    void* out_ctx,
    NexusFleetSliceCb out_cb);

} // extern "C"

namespace nexus::fleet {

struct FleetLimits {
    uint64_t max_ticks = 200000;
    size_t max_heap_bytes = 8u * 1024u * 1024u;
    size_t max_callstack_depth = 64;
};

class FleetHostBridge {
public:
    FleetHostBridge() = default;
    ~FleetHostBridge() { reset(); }

    FleetHostBridge(const FleetHostBridge&) = delete;
    FleetHostBridge& operator=(const FleetHostBridge&) = delete;

    [[nodiscard]] bool load(std::string_view dir, std::string& out_error) {
        reset();
        SinkCtx ctx{nullptr, &out_error, false};
        raw_ = nexus_fleet_bundle_load(dir.data(), dir.size(), &ctx, &FleetHostBridge::on_slice);
        return raw_ != nullptr;
    }

    void reset() noexcept {
        if (raw_) {
            nexus_fleet_bundle_free(raw_);
            raw_ = nullptr;
        }
    }

    void reset_host_state() const noexcept {
        if (raw_) nexus_fleet_reset_host(raw_);
    }

    [[nodiscard]] uint64_t host_rev() const noexcept {
        return raw_ ? nexus_fleet_host_rev(raw_) : 0u;
    }

    [[nodiscard]] bool is_loaded() const noexcept { return raw_ != nullptr; }

    [[nodiscard]] size_t frozen_heap_bytes() const noexcept {
        return raw_ ? nexus_fleet_bundle_frozen_heap_bytes(raw_) : 0u;
    }

    [[nodiscard]] bool call_into(
        std::string_view mod_name,
        std::string_view fn_name,
        std::string_view args_json,
        std::string& out_result,
        std::string& out_error,
        FleetLimits lim = FleetLimits{}) const {
        if (!raw_) {
            out_result.clear();
            out_error = "no bundle loaded";
            return false;
        }
        SinkCtx ctx{&out_result, &out_error, false};
        nexus_fleet_call_slice(
            raw_,
            mod_name.data(),
            mod_name.size(),
            fn_name.data(),
            fn_name.size(),
            args_json.data(),
            args_json.size(),
            lim.max_ticks,
            lim.max_heap_bytes,
            lim.max_callstack_depth,
            &ctx,
            &FleetHostBridge::on_slice);
        return ctx.ok;
    }

    [[nodiscard]] static bool eval_adhoc(
        std::string_view script,
        std::string& out_result,
        std::string& out_error,
        FleetLimits lim = FleetLimits{4000, 256u * 1024u, 20}) {
        SinkCtx ctx{&out_result, &out_error, false};
        nexus_fleet_eval_adhoc(
            script.data(),
            script.size(),
            lim.max_ticks,
            lim.max_heap_bytes,
            lim.max_callstack_depth,
            &ctx,
            &FleetHostBridge::on_slice);
        return ctx.ok;
    }

private:
    struct SinkCtx {
        std::string* result = nullptr;
        std::string* error = nullptr;
        bool ok = false;
    };

    static void on_slice(void* raw_ctx, int32_t ok, const char* ptr, size_t len) noexcept {
        auto* ctx = static_cast<SinkCtx*>(raw_ctx);
        if (!ctx) return;
        try {
            ctx->ok = (ok != 0);
            if (ok != 0) {
                if (ctx->result) {
                    if (ptr && len > 0u) ctx->result->assign(ptr, len);
                    else ctx->result->clear();
                }
                if (ctx->error) ctx->error->clear();
            } else {
                if (ctx->result) ctx->result->clear();
                if (ctx->error) {
                    if (ptr && len > 0u) ctx->error->assign(ptr, len);
                    else ctx->error->assign("Fleet Starlark call failed");
                }
            }
        } catch (...) {
            ctx->ok = false;
        }
    }

    NexusFleetBundle* raw_ = nullptr;
};

} // namespace nexus::fleet
