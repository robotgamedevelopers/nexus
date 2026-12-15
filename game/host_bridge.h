#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

extern "C" {

struct NexusGameBundle;

using NexusGameSliceCb = void (*)(void* ctx, int32_t ok, const char* ptr, size_t len);

NexusGameBundle* nexus_game_bundle_load(
    const char* root_ptr,
    size_t root_len,
    void* err_ctx,
    NexusGameSliceCb err_cb);

void nexus_game_bundle_free(NexusGameBundle* bundle);
size_t nexus_game_bundle_frozen_heap_bytes(const NexusGameBundle* bundle);

void nexus_game_call_slice(
    const NexusGameBundle* bundle,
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
    NexusGameSliceCb out_cb);

void nexus_game_eval_adhoc(
    const char* script_ptr,
    size_t script_len,
    uint64_t max_ticks,
    size_t max_heap_bytes,
    size_t max_callstack_depth,
    void* out_ctx,
    NexusGameSliceCb out_cb);

} // extern "C"

namespace nexus::game {

struct CallLimits {
    uint64_t max_ticks = 1500000;
    size_t max_heap_bytes = 16u * 1024u * 1024u;
    size_t max_callstack_depth = 64;
};

class GameHostBridge {
public:
    GameHostBridge() = default;
    ~GameHostBridge() { reset(); }

    GameHostBridge(const GameHostBridge&) = delete;
    GameHostBridge& operator=(const GameHostBridge&) = delete;

    [[nodiscard]] bool load(std::string_view root_dir, std::string& out_error) {
        reset();
        SinkCtx ctx{nullptr, &out_error, false};
        raw_ = nexus_game_bundle_load(root_dir.data(), root_dir.size(), &ctx, &GameHostBridge::on_slice);
        return raw_ != nullptr;
    }

    void reset() noexcept {
        if (raw_) {
            nexus_game_bundle_free(raw_);
            raw_ = nullptr;
        }
    }

    [[nodiscard]] bool is_loaded() const noexcept { return raw_ != nullptr; }

    [[nodiscard]] size_t frozen_heap_bytes() const noexcept {
        return raw_ ? nexus_game_bundle_frozen_heap_bytes(raw_) : 0u;
    }

    [[nodiscard]] bool call_into(
        std::string_view mod_name,
        std::string_view fn_name,
        std::string_view args_json,
        std::string& out_result,
        std::string& out_error,
        CallLimits lim = CallLimits{}) const {
        if (!raw_) {
            out_result.clear();
            out_error = "no bundle loaded";
            return false;
        }
        SinkCtx ctx{&out_result, &out_error, false};
        nexus_game_call_slice(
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
            &GameHostBridge::on_slice);
        return ctx.ok;
    }

    [[nodiscard]] static bool eval_adhoc(
        std::string_view script,
        std::string& out_result,
        std::string& out_error,
        CallLimits lim = CallLimits{4000, 256u * 1024u, 20}) {
        SinkCtx ctx{&out_result, &out_error, false};
        nexus_game_eval_adhoc(
            script.data(),
            script.size(),
            lim.max_ticks,
            lim.max_heap_bytes,
            lim.max_callstack_depth,
            &ctx,
            &GameHostBridge::on_slice);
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
                    else ctx->error->assign("Starlark evaluation failed");
                }
            }
        } catch (...) {
            ctx->ok = false;
        }
    }

    NexusGameBundle* raw_ = nullptr;
};

} // namespace nexus::game
