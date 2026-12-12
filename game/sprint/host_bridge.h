#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <mutex>
#include <string_view>

extern "C" {

struct NexusSprintBundle;
using NexusSprintSliceCb = void (*)(void* ctx, int32_t ok, const char* ptr, size_t len);

using NexusSprintSyncFn = void (*)(void* ctx);

NexusSprintBundle* nexus_sprint_bundle_load(
    const char* root_ptr,
    size_t root_len,
    void* sync_ctx,
    NexusSprintSyncFn lock_fn,
    NexusSprintSyncFn unlock_fn,
    void* err_ctx,
    NexusSprintSliceCb err_cb);

void nexus_sprint_bundle_free(NexusSprintBundle* bundle);
size_t nexus_sprint_bundle_frozen_heap_bytes(const NexusSprintBundle* bundle);
void nexus_sprint_reset_host(const NexusSprintBundle* bundle);
void nexus_sprint_inject_conflict(const NexusSprintBundle* bundle, const char* key_ptr, size_t key_len);

int32_t nexus_sprint_set_bus_session(
    const NexusSprintBundle* bundle,
    const char* seat_ptr,
    size_t seat_len,
    const char* sess_ptr,
    size_t sess_len);

int32_t nexus_sprint_set_stream_base(
    const NexusSprintBundle* bundle,
    const char* stream_ptr,
    size_t stream_len,
    const char* base_ptr,
    size_t base_len);

int32_t nexus_sprint_setup_git_head(
    const NexusSprintBundle* bundle,
    const char* stream_ptr,
    size_t stream_len,
    const char* branch_ptr,
    size_t branch_len,
    const char* base_ptr,
    size_t base_len,
    const char* head_ptr,
    size_t head_len,
    const char* path_ptr,
    size_t path_len,
    const char* author_name_ptr,
    size_t author_name_len,
    const char* author_mail_ptr,
    size_t author_mail_len,
    const char* gate_cmd_ptr,
    size_t gate_cmd_len,
    int32_t gate_ok);

void nexus_sprint_call_slice(
    const NexusSprintBundle* bundle,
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
    NexusSprintSliceCb out_cb);

void nexus_sprint_eval_adhoc(
    const char* script_ptr,
    size_t script_len,
    uint64_t max_ticks,
    size_t max_heap_bytes,
    size_t max_callstack_depth,
    void* out_ctx,
    NexusSprintSliceCb out_cb);

} // extern "C"

namespace nexus::sprint {

struct SprintLimits {
    uint64_t max_ticks = 500000;
    size_t max_heap_bytes = 16u * 1024u * 1024u;
    size_t max_callstack_depth = 64;
};

class SprintHostBridge {
public:
    SprintHostBridge() = default;
    ~SprintHostBridge() { reset(); }

    SprintHostBridge(const SprintHostBridge&) = delete;
    SprintHostBridge& operator=(const SprintHostBridge&) = delete;

    [[nodiscard]] bool load(std::string_view repo_root, std::string& out_error) {
        reset();
        SinkCtx ctx{nullptr, &out_error, false};
        raw_ = nexus_sprint_bundle_load(
            repo_root.data(),
            repo_root.size(),
            &sync_mu_,
            &SprintHostBridge::on_lock,
            &SprintHostBridge::on_unlock,
            &ctx,
            &SprintHostBridge::on_slice);
        return raw_ != nullptr;
    }

    void reset() noexcept {
        if (raw_) {
            nexus_sprint_bundle_free(raw_);
            raw_ = nullptr;
        }
    }

    void reset_host_state() const noexcept {
        if (raw_) nexus_sprint_reset_host(raw_);
    }

    void inject_conflict(std::string_view key) const noexcept {
        if (raw_) nexus_sprint_inject_conflict(raw_, key.data(), key.size());
    }

    [[nodiscard]] bool set_bus_session(std::string_view seat, std::string_view sess) const noexcept {
        return raw_ && nexus_sprint_set_bus_session(raw_, seat.data(), seat.size(), sess.data(), sess.size()) != 0;
    }

    [[nodiscard]] bool set_stream_base(std::string_view stream, std::string_view base_sha) const noexcept {
        return raw_ && nexus_sprint_set_stream_base(raw_, stream.data(), stream.size(), base_sha.data(), base_sha.size()) != 0;
    }

    [[nodiscard]] bool setup_git_head(
        std::string_view stream,
        std::string_view branch,
        std::string_view base_sha,
        std::string_view head_sha,
        std::string_view path,
        std::string_view author_name,
        std::string_view author_mail,
        std::string_view gate_cmd,
        bool gate_ok) const noexcept {
        return raw_ &&
               nexus_sprint_setup_git_head(
                   raw_,
                   stream.data(),
                   stream.size(),
                   branch.data(),
                   branch.size(),
                   base_sha.data(),
                   base_sha.size(),
                   head_sha.data(),
                   head_sha.size(),
                   path.data(),
                   path.size(),
                   author_name.data(),
                   author_name.size(),
                   author_mail.data(),
                   author_mail.size(),
                   gate_cmd.data(),
                   gate_cmd.size(),
                   gate_ok ? 1 : 0) != 0;
    }

    [[nodiscard]] bool is_loaded() const noexcept { return raw_ != nullptr; }

    [[nodiscard]] size_t frozen_heap_bytes() const noexcept {
        return raw_ ? nexus_sprint_bundle_frozen_heap_bytes(raw_) : 0u;
    }

    [[nodiscard]] bool call_into(
        std::string_view mod_name,
        std::string_view fn_name,
        std::string_view args_json,
        std::string& out_result,
        std::string& out_error,
        SprintLimits lim = SprintLimits{}) const {
        if (!raw_) {
            out_result.clear();
            out_error = "no bundle loaded";
            return false;
        }
        SinkCtx ctx{&out_result, &out_error, false};
        nexus_sprint_call_slice(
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
            &SprintHostBridge::on_slice);
        return ctx.ok;
    }

    [[nodiscard]] static bool eval_adhoc(
        std::string_view script,
        std::string& out_result,
        std::string& out_error,
        SprintLimits lim = SprintLimits{4000, 256u * 1024u, 20}) {
        SinkCtx ctx{&out_result, &out_error, false};
        nexus_sprint_eval_adhoc(
            script.data(),
            script.size(),
            lim.max_ticks,
            lim.max_heap_bytes,
            lim.max_callstack_depth,
            &ctx,
            &SprintHostBridge::on_slice);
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
                    else ctx->error->assign("Sprint Starlark call failed");
                }
            }
        } catch (...) {
            ctx->ok = false;
        }
    }

    static void on_lock(void* p) noexcept { static_cast<std::mutex*>(p)->lock(); }
    static void on_unlock(void* p) noexcept { static_cast<std::mutex*>(p)->unlock(); }

    mutable std::mutex sync_mu_;
    NexusSprintBundle* raw_ = nullptr;
};

} // namespace nexus::sprint
